#define _GNU_SOURCE
#include "net.h"
#include "journal.h"
#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>

#define PREFIX "T7-"
#define CONN_MAX 128
#define AGE_MS 5000

typedef enum { QUEUED, RUNNING, DONE, TIMEOUT, SIGNALLED, CANCELLED } State;
static const char *const states[] = {"QUEUED", "RUNNING", "DONE", "KILLED TIMEOUT", "KILLED SIGNAL", "CANCELLED"};
typedef struct Job {
    int id, limit, priority, detail, worker, cancel;
    int64_t enqueued;
    State state;
    char *cmd_hex;
    struct Job *next;
} Job;
typedef struct { int fd, local, worker_id; } Connection;

static Job *head, **tail = &head;
static int next_id = 1, journal, out_dir;
static _Atomic int connections;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t stop;
static const char *token;
static void term(int sig) { (void)sig; stop = 1; }

static Job *find(int id) {
    for (Job *j = head; j; j = j->next) if (j->id == id) return j;
    return NULL;
}

static Job *new_job(int id, int limit, int pri, const char *hex) {
    Job *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->cmd_hex = strdup(hex);
    if (!j->cmd_hex) { free(j); return NULL; }
    j->id = id; j->limit = limit; j->priority = pri; j->enqueued = now_ms();
    return j;
}

static void add(Job *j) {
    *tail = j; tail = &j->next;
    if (j->id >= next_id) next_id = j->id + 1;
}

/* Change in-memory state only. This is also used during replay. */
static void apply_state(Job *j, State state, int detail, int worker) {
    j->state = state; j->detail = detail; j->worker = worker;
    if (state != RUNNING) j->cancel = 0;
    if (state == QUEUED) j->enqueued = now_ms();
}

static void record(const char *line) {
    if (journal_append(journal, line) == -1) {
        /* Fail closed: do not acknowledge a transition we could not persist. */
        perror("server: journal append");
        _Exit(1);
    }
}

static void state_change(Job *j, State state, int detail, int worker) {
    char line[96];
    snprintf(line, sizeof line, "STATE %d %d %d", j->id, state, detail);
    record(line);
    apply_state(j, state, detail, worker);
}

static void replay(char *line) {
    int id, limit, pri, state, detail;
    char hex[2 * COMMAND_MAX + 1];
    if (sscanf(line, "SUBMIT %d %d %d %3800s", &id, &limit, &pri, hex) == 4 &&
        id > 0 && id < INT_MAX && limit > 0 && pri >= 0 && pri <= 9 && !find(id)) {
        Job *j = new_job(id, limit, pri, hex);
        if (!j) { perror("server: replay"); exit(1); }
        add(j);
    } else if (sscanf(line, "STATE %d %d %d", &id, &state, &detail) == 3 &&
               state >= QUEUED && state <= CANCELLED) {
        Job *j = find(id);
        if (j) apply_state(j, (State)state, detail, 0);
    }
}

static void output_name(int id, char name[32]) { snprintf(name, 32, "%d.out", id); }

static void save_output(int id, const void *data, size_t n) {
    char name[32], temp[32];
    output_name(id, name);
    snprintf(temp, sizeof temp, "%d.tmp", id);
    int fd = openat(out_dir, temp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0 || write_all(fd, data, n) || fsync(fd) || close(fd) ||
        renameat(out_dir, temp, out_dir, name) || fsync(out_dir)) {
        perror("server: output commit");
        _Exit(1);
    }
}

static int effective(const Job *j, int64_t now) {
    int64_t aged = j->priority + (now - j->enqueued) / AGE_MS;
    return aged < 9 ? (int)aged : 9;
}

/* Priority with aging. List order breaks ties in favor of lower IDs. */
static Job *pick(int64_t now) {
    Job *best = NULL;
    for (Job *j = head; j; j = j->next) {
        if (j->state != QUEUED) continue;
        if (!best || effective(j, now) > effective(best, now)) best = j;
    }
    return best;
}

static void status_line(const Job *j, char out[128]) {
    if (j->state == DONE || j->state == SIGNALLED)
        snprintf(out, 128, PREFIX "%d %s %d", j->id, states[j->state], j->detail);
    else snprintf(out, 128, PREFIX "%d %s", j->id, states[j->state]);
}

static char *word(char **rest) { return strsep(rest, " "); }

static int send_response(int fd, int rc, const char *text) {
    char line[192];
    snprintf(line, sizeof line, "R %d %s", rc, text);
    return send_line(fd, line, 1000);
}

static void client_request(int fd, char *rest) {
    char *verb = word(&rest);
    if (!verb || !rest) { send_response(fd, 1, "BAD REQUEST"); return; }
    if (strcmp(verb, "SUB") == 0) {
        int timeout, pri;
        char *t = word(&rest), *p = word(&rest);
        char raw[COMMAND_MAX];
        ssize_t n = rest ? hex_decode(rest, raw, sizeof raw) : -1;
        if (!number(t, 1, INT_MAX, &timeout) || !number(p, 0, 9, &pri) ||
            n <= 0 || memchr(raw, 0, (size_t)n)) {
            send_response(fd, 1, "BAD SUBMIT"); return;
        }
        pthread_mutex_lock(&lock);
        Job *j = next_id < INT_MAX ? new_job(next_id, timeout, pri, rest) : NULL;
        if (!j) { pthread_mutex_unlock(&lock); send_response(fd, 1, "NO JOB SPACE"); return; }
        char line[JOURNAL_LINE], id[32];
        snprintf(line, sizeof line, "SUBMIT %d %d %d %s", j->id, timeout, pri, rest);
        record(line);
        add(j);
        snprintf(id, sizeof id, PREFIX "%d", j->id);
        printf("server: job accepted %s timeout=%d priority=%d\n", id, timeout, pri);
        pthread_mutex_unlock(&lock);
        send_response(fd, 0, id);
        return;
    }

    int id;
    if (strlen(rest) > 48 || strchr(rest, ' ')) { send_response(fd, 1, "BAD ID"); return; }
    pthread_mutex_lock(&lock);
    Job *j = strncmp(rest, PREFIX, strlen(PREFIX)) == 0 &&
             number(rest + strlen(PREFIX), 1, INT_MAX, &id) ? find(id) : NULL;
    char text[128];
    snprintf(text, sizeof text, PREFIX "%d", j ? j->id : 0);
    if (!j || strcmp(rest, text) != 0) {
        pthread_mutex_unlock(&lock);
        snprintf(text, sizeof text, "%s UNKNOWN", rest);
        send_response(fd, 2, text);
        return;
    }
    if (!strcmp(verb, "STATUS")) {
        status_line(j, text);
        pthread_mutex_unlock(&lock);
        send_response(fd, 0, text);
    } else if (!strcmp(verb, "CANCEL")) {
        int requested = j->state <= RUNNING;
        if (j->state == QUEUED) {
            save_output(j->id, "", 0);
            state_change(j, CANCELLED, 0, 0);
        } else if (j->state == RUNNING) j->cancel = 1;
        int64_t deadline = now_ms() + 1200;
        while (requested && j->state == RUNNING && now_ms() < deadline) {
            pthread_mutex_unlock(&lock);
            struct timespec nap = {.tv_nsec = 15 * 1000 * 1000};
            nanosleep(&nap, NULL);
            pthread_mutex_lock(&lock);
        }
        if (requested && j->state == QUEUED) {
            save_output(j->id, "", 0);
            state_change(j, CANCELLED, 0, 0);
        }
        int ok = requested && j->state == CANCELLED;
        snprintf(text, sizeof text, PREFIX "%d %s", j->id,
                 ok ? "CANCELLED" : j->state <= RUNNING ? "CANCEL PENDING" : "ALREADY FINISHED");
        pthread_mutex_unlock(&lock);
        send_response(fd, ok ? 0 : 1, text);
    } else if (!strcmp(verb, "FETCH")) {
        int finished = j->state > RUNNING;
        pthread_mutex_unlock(&lock);
        if (!finished) {
            snprintf(text, sizeof text, PREFIX "%d NOT FINISHED", id);
            send_response(fd, 1, text);
            return;
        }
        char name[32];
        output_name(id, name);
        int file = openat(out_dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        struct stat st;
        if (file < 0 || fstat(file, &st) || st.st_size < 0 || st.st_size > OUTPUT_MAX) {
            if (file >= 0) close(file);
            send_response(fd, 1, "OUTPUT UNAVAILABLE"); return;
        }
        snprintf(text, sizeof text, "DATA %ld", (long)st.st_size);
        if (send_line(fd, text, 1000) == 0) {
            char buf[8192];
            ssize_t n;
            while ((n = read(file, buf, sizeof buf)) > 0)
                if (send_bytes(fd, buf, (size_t)n, 1000)) break;
        }
        close(file);
    } else {
        pthread_mutex_unlock(&lock);
        send_response(fd, 1, "BAD VERB");
    }
}

static int handle_result(int who, char *line) {
    char *verb = word(&line), *id_s = word(&line), *state_s = word(&line), *detail_s = word(&line);
    int id, state, detail;
    if (!verb || strcmp(verb, "RESULT") || !number(id_s, 1, INT_MAX, &id) ||
        !number(state_s, DONE, CANCELLED, &state) || !number(detail_s, 0, 255, &detail) || !line)
        return -1;
    unsigned char *data = malloc(OUTPUT_MAX);
    if (!data) return -1;
    ssize_t n = hex_decode(line, data, OUTPUT_MAX);
    if (n < 0) { free(data); return -1; }
    pthread_mutex_lock(&lock);
    Job *j = find(id);
    if (j && j->state == RUNNING && j->worker == who) {
        save_output(id, data, (size_t)n);
        state_change(j, (State)state, detail, 0);
        char text[128]; status_line(j, text);
        printf("server: job finished %s bytes=%zd\n", text, n);
    }
    pthread_mutex_unlock(&lock);
    free(data);
    return 0;
}

static void serve_worker(Connection *c, Reader *r, int capacity) {
    int fd = c->fd, who = c->worker_id;
    if (send_line(fd, "READY", 1000)) return;
    printf("server: worker %d connected K=%d\n", who, capacity);
    for (;;) {
        char message[2 * COMMAND_MAX + 128] = {0};
        pthread_mutex_lock(&lock);
        int busy = 0;
        for (Job *j = head; j; j = j->next) {
            if (j->state != RUNNING || j->worker != who) continue;
            busy++;
            if (j->cancel == 1 && !message[0]) {
                snprintf(message, sizeof message, "STOP %d", j->id);
                j->cancel = 2;
            }
        }
        if (!message[0] && busy < capacity) {
            int64_t now = now_ms();
            Job *j = pick(now);
            if (j) {
                printf("server: dispatch " PREFIX "%d to worker=%d base=%d effective=%d\n",
                       j->id, who, j->priority, effective(j, now));
                state_change(j, RUNNING, 0, who);
                snprintf(message, sizeof message, "RUN %d %d %s", j->id, j->limit, j->cmd_hex);
            }
        }
        pthread_mutex_unlock(&lock);
        if (message[0] && send_line(fd, message, 500)) break;
        int rc = read_line(fd, r, message[0] ? 1 : 20);
        if (rc < 0 || (rc == 1 && handle_result(who, r->line))) break;
    }
    pthread_mutex_lock(&lock);
    for (Job *j = head; j; j = j->next) {
        if (j->state == RUNNING && j->worker == who) {
            if (j->cancel) { save_output(j->id, "", 0); state_change(j, CANCELLED, 0, 0); }
            else state_change(j, QUEUED, 0, 0);
        }
    }
    pthread_mutex_unlock(&lock);
    printf("server: worker %d disconnected\n", who);
}

static void *serve(void *arg) {
    Connection *c = arg;
    Reader r = {0};
    if (read_line(c->fd, &r, 12000) == 1) {
        char *rest = r.line, *role = word(&rest), *key = word(&rest);
        if (key && ((c->local && !strcmp(token, "-") && !strcmp(key, "-")) ||
                    (strcmp(token, "-") && !strcmp(token, key)))) {
            int capacity;
            if (!strcmp(role, "C")) client_request(c->fd, rest);
            else if (!strcmp(role, "W") && number(rest, 1, SLOT_MAX, &capacity))
                serve_worker(c, &r, capacity);
        } else send_response(c->fd, 1, "ACCESS DENIED");
    }
    free(r.line);
    close(c->fd);
    free(c);
    atomic_fetch_sub(&connections, 1);
    return NULL;
}

int main(int argc, char **argv) {
    int port;
    if (argc != 2 || !number(argv[1], 1, 65535, &port) || !(token = session_token())) {
        fputs("usage: server <port> (optional OS_JOB_TOKEN: 16–96 alphanumeric/underscore characters)\n", stderr);
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct sigaction sa = {.sa_handler = term};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL);
    int listener = tcp_listen(argv[1]);
    if (listener == -1) { perror("server: listen"); return 1; }
    if (mkdir("out", 0700) && errno != EEXIST) { perror("server: mkdir out"); return 1; }
    out_dir = open("out", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (out_dir < 0) { perror("server: open out"); return 1; }
    journal = journal_open("jobs.log");
    if (journal < 0) { perror("server: open journal"); return 1; }
    int r = journal_read_open("jobs.log");
    if (r < 0) { perror("server: read journal"); return 1; }
    char line[JOURNAL_LINE];
    while (journal_next(r, line, sizeof line) == 1) replay(line);
    journal_read_close(r);
    for (Job *j = head; j; j = j->next) {
        if (j->state == RUNNING) {
            state_change(j, QUEUED, 0, 0);
            printf("server: recovered " PREFIX "%d to QUEUED\n", j->id);
        }
    }
    printf("server: listening on port %d\n", port);
    int serial = 0;
    struct pollfd p = {.fd = listener, .events = POLLIN};
    while (!stop) {
        if (poll(&p, 1, 100) <= 0 || stop) continue;
        struct sockaddr_in peer;
        socklen_t n = sizeof peer;
        int fd = accept4(listener, (struct sockaddr *)&peer, &n, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd < 0) continue;
        if (atomic_load(&connections) >= CONN_MAX) { close(fd); continue; }
        Connection *c = malloc(sizeof *c);
        if (!c) { close(fd); continue; }
        *c = (Connection){fd, (ntohl(peer.sin_addr.s_addr) >> 24) == 127, ++serial};
        pthread_t thread;
        atomic_fetch_add(&connections, 1);
        printf("server: client connected connection=%d\n", serial);
        if (pthread_create(&thread, NULL, serve, c)) {
            atomic_fetch_sub(&connections, 1); close(fd); free(c);
        } else pthread_detach(thread);
    }
    close(listener);
    puts("server: shutdown");
    return 0;
}
