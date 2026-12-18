/* worker.c - Worker and limits component.
 *
 * Wire format used by this worker (one line per message, '\n' at the end):
 *
 *   worker -> server   HELLO <K>
 *   server -> worker   RUN <id> <timeout-seconds> <command...>
 *   server -> worker   CANCEL <id>
 *   worker -> server   STARTED <id>
 *   worker -> server   REJECT <id>                 (no free slot / fork failed)
 *   worker -> server   REPORT <id> <outlen> <STATE words...>\n<outlen bytes>
 *
 *   STATE is one of: DONE <code> | KILLED TIMEOUT | KILLED SIGNAL <n> | CANCELLED
 *   The output (stdout+stderr, same pipe) follows the header line as exactly
 *   <outlen> raw bytes: a length prefix, so it may end without a newline.
 *
 * Rules kept here:
 *   - the ONLY place that calls fork() is run_job()
 *   - every job is its own process group; kill is kill(-pid, SIGKILL)
 *   - the reason for a kill is stored BEFORE the kill (waitpid cannot tell)
 *   - every child is reaped, every pipe end and the socket are closed
 *   - SIGTERM: kill all jobs, reap them, report KILLED SIGNAL 9, exit
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAXOUT  (1 << 20)   /* we keep at most 1 MiB of output per job */
#define MAXK    64
#define TICK_MS 50

enum { R_NONE = 0, R_TIMEOUT, R_CANCEL, R_SHUTDOWN };

struct job {
    int       used;
    char      id[32];
    pid_t     pid;          /* also the process group id */
    int       fd;           /* read end of the output pipe, -1 when closed */
    long long deadline_ms;
    int       reason;       /* why WE killed it */
    char     *out;
    size_t    len, cap;
};

static struct job jobs[MAXK];
static int K = 1;
static int sock = -1;
static int shutting = 0;
static volatile sig_atomic_t stop_flag = 0;

static void on_term(int s) { (void)s; stop_flag = 1; }
static void on_chld(int s) { (void)s; }   /* only wakes poll() up */

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---------- talking to the server ---------- */

static int send_all(const char *buf, size_t n)
{
    int flags = MSG_NOSIGNAL | (shutting ? MSG_DONTWAIT : 0);
    size_t off = 0;

    while (off < n) {
        ssize_t w = send(sock, buf + off, n - off, flags);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;                  /* best effort: never hang */
        }
        off += (size_t)w;
    }
    return 0;
}

static void send_line(const char *fmt, const char *id)
{
    char b[128];
    int n = snprintf(b, sizeof b, fmt, id);
    send_all(b, (size_t)n);
}

static void send_report(struct job *j, const char *state)
{
    char head[160];
    int n = snprintf(head, sizeof head, "REPORT %s %zu %s\n", j->id, j->len, state);

    if (send_all(head, (size_t)n) == 0 && j->len > 0)
        send_all(j->out, j->len);
}

/* ---------- output capture ---------- */

static void append_out(struct job *j, const char *b, size_t n)
{
    if (j->len >= MAXOUT)
        return;                         /* over the limit: drop, keep draining */
    if (j->len + n > MAXOUT)
        n = MAXOUT - j->len;
    if (j->len + n > j->cap) {
        size_t nc = j->cap ? j->cap * 2 : 4096;
        while (nc < j->len + n)
            nc *= 2;
        char *p = realloc(j->out, nc);
        if (!p)
            return;
        j->out = p;
        j->cap = nc;
    }
    memcpy(j->out + j->len, b, n);
    j->len += n;
}

/* non-blocking read of what is in the pipe now; EOF closes the fd */
static void read_job(struct job *j)
{
    char b[8192];
    int rounds;

    for (rounds = 0; rounds < 16 && j->fd >= 0; rounds++) {
        ssize_t r = read(j->fd, b, sizeof b);
        if (r > 0) {
            append_out(j, b, (size_t)r);
            continue;
        }
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0 && errno == EAGAIN)
            return;
        close(j->fd);                   /* EOF or a real error */
        j->fd = -1;
    }
}

/* ---------- the only function that forks ---------- */

static int run_job(struct job *j, const char *id, int timeout, const char *cmd)
{
    int p[2];
    pid_t pid;

    if (pipe2(p, O_CLOEXEC) < 0)
        return -1;
    pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
    if (pid == 0) {
        sigset_t empty;
        int nul;

        setpgid(0, 0);                  /* the job is its own process group */
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) {
            dup2(nul, 0);
            if (nul > 2)
                close(nul);
        }
        dup2(p[1], 1);                  /* stdout and stderr: ONE pipe, */
        dup2(p[1], 2);                  /* so the order is preserved    */
        close(p[0]);
        close(p[1]);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    setpgid(pid, pid);                  /* parent too: no race with the child */
    close(p[1]);                        /* the parent only reads */
    fcntl(p[0], F_SETFL, O_NONBLOCK);

    memset(j, 0, sizeof *j);
    j->used = 1;
    snprintf(j->id, sizeof j->id, "%s", id);
    j->pid = pid;
    j->fd = p[0];
    j->deadline_ms = now_ms() + (long long)timeout * 1000;
    return 0;
}

/* the reason is written BEFORE the kill; the first reason wins */
static void kill_job(struct job *j, int why)
{
    if (j->reason == R_NONE)
        j->reason = why;
    kill(-j->pid, SIGKILL);             /* minus: the whole group */
}

static void state_string(struct job *j, int st, char *buf, size_t n)
{
    if (WIFSIGNALED(st)) {
        if (j->reason == R_TIMEOUT)
            snprintf(buf, n, "KILLED TIMEOUT");
        else if (j->reason == R_CANCEL)
            snprintf(buf, n, "CANCELLED");
        else
            snprintf(buf, n, "KILLED SIGNAL %d", WTERMSIG(st));
    } else {
        snprintf(buf, n, "DONE %d", WEXITSTATUS(st));
    }
}

/* the child was reaped: collect the rest, report, free the slot */
static void finalize(struct job *j, int st)
{
    char state[64];

    read_job(j);                        /* what is still in the pipe */
    if (j->fd >= 0) {
        close(j->fd);
        j->fd = -1;
    }
    kill(-j->pid, SIGKILL);             /* leftovers of the group (background jobs) */
    state_string(j, st, state, sizeof state);
    fprintf(stderr, "worker: %s %s (%zu bytes)\n", j->id, state, j->len);
    send_report(j, state);
    free(j->out);
    memset(j, 0, sizeof *j);
    j->fd = -1;
}

static struct job *find_pid(pid_t pid)
{
    int i;
    for (i = 0; i < K; i++)
        if (jobs[i].used && jobs[i].pid == pid)
            return &jobs[i];
    return NULL;
}

static struct job *find_id(const char *id)
{
    int i;
    for (i = 0; i < K; i++)
        if (jobs[i].used && strcmp(jobs[i].id, id) == 0)
            return &jobs[i];
    return NULL;
}

/* ---------- messages from the server ---------- */

static void handle_line(const char *line)
{
    if (strncmp(line, "RUN ", 4) == 0) {
        char id[32];
        int to = 0, off = 0, i;
        const char *cmd;
        struct job *slot = NULL;

        if (sscanf(line + 4, "%31s %d %n", id, &to, &off) < 2 || off == 0)
            return;
        cmd = line + 4 + off;
        if (to < 1)
            to = 1;
        for (i = 0; i < K; i++)
            if (!jobs[i].used) {
                slot = &jobs[i];
                break;
            }
        if (!slot || run_job(slot, id, to, cmd) < 0) {
            send_line("REJECT %s\n", id);
            return;
        }
        fprintf(stderr, "worker: %s started: %s\n", id, cmd);
        send_line("STARTED %s\n", id);
    } else if (strncmp(line, "CANCEL ", 7) == 0) {
        struct job *j = find_id(line + 7);
        if (j)
            kill_job(j, R_CANCEL);
    }
}

static char ibuf[8192];
static size_t ilen;

static int read_server(void)            /* -1: the server is gone */
{
    ssize_t r = read(sock, ibuf + ilen, sizeof ibuf - ilen - 1);
    char *nl;

    if (r == 0)
        return -1;
    if (r < 0)
        return (errno == EINTR || errno == EAGAIN) ? 0 : -1;
    ilen += (size_t)r;
    while ((nl = memchr(ibuf, '\n', ilen)) != NULL) {   /* one read != one line */
        size_t used = (size_t)(nl - ibuf) + 1;
        *nl = '\0';
        if (nl > ibuf && nl[-1] == '\r')
            nl[-1] = '\0';
        handle_line(ibuf);
        memmove(ibuf, ibuf + used, ilen - used);
        ilen -= used;
    }
    if (ilen >= sizeof ibuf - 1)
        ilen = 0;                       /* a line that never ends: drop it */
    return 0;
}

/* ---------- shutdown: kill, reap, report, exit ---------- */

static void shutdown_all(void)
{
    int i, left = 0, st;
    pid_t pid;

    shutting = 1;                       /* reports become best effort */
    for (i = 0; i < K; i++)
        if (jobs[i].used) {
            kill_job(&jobs[i], R_SHUTDOWN);
            left++;
        }
    while (left > 0) {
        struct job *j;
        pid = waitpid(-1, &st, 0);
        if (pid < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        j = find_pid(pid);
        if (j) {
            finalize(j, st);
            left--;
        }
    }
    if (sock >= 0) {
        close(sock);
        sock = -1;
    }
}

/* ---------- main ---------- */

int main(int argc, char **argv)
{
    struct addrinfo hints, *res, *ai;
    struct sigaction sa;
    struct timeval tv = { 5, 0 };
    char hello[32];
    int i, lost = 0;

    if (argc < 3 || argc > 4) {
        fprintf(stderr, "usage: %s <server-host> <server-port> [K]\n", argv[0]);
        return 1;
    }
    if (argc == 4) {
        K = atoi(argv[3]);
        if (K < 1 || K > MAXK) {
            fprintf(stderr, "worker: K must be 1..%d\n", MAXK);
            return 1;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);

    memset(&sa, 0, sizeof sa);          /* no SA_RESTART: poll() must wake up */
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = on_chld;
    sigaction(SIGCHLD, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(argv[1], argv[2], &hints, &res) != 0)
        res = NULL;
    for (ai = res; ai; ai = ai->ai_next) {
        sock = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (sock < 0)
            continue;
        if (connect(sock, ai->ai_addr, ai->ai_addrlen) == 0)
            break;
        close(sock);
        sock = -1;
    }
    if (res)
        freeaddrinfo(res);
    if (sock < 0) {
        fprintf(stderr, "worker: cannot connect to %s:%s\n", argv[1], argv[2]);
        return 3;
    }
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    snprintf(hello, sizeof hello, "HELLO %d\n", K);
    send_all(hello, strlen(hello));
    printf("worker: connected to %s:%s, K=%d\n", argv[1], argv[2], K);

    for (i = 0; i < MAXK; i++)
        jobs[i].fd = -1;

    while (!stop_flag && !lost) {
        struct pollfd pf[MAXK + 1];
        struct job *pj[MAXK + 1];
        int n = 0, r, k, status;
        long long t;
        pid_t pid;

        pf[n].fd = sock;
        pf[n].events = POLLIN;
        pj[n++] = NULL;
        for (k = 0; k < K; k++)
            if (jobs[k].used && jobs[k].fd >= 0) {
                pf[n].fd = jobs[k].fd;
                pf[n].events = POLLIN;
                pj[n++] = &jobs[k];
            }

        r = poll(pf, (nfds_t)n, TICK_MS);
        if (r > 0)
            for (k = 0; k < n; k++) {
                if (!(pf[k].revents & (POLLIN | POLLHUP | POLLERR)))
                    continue;
                if (pj[k] == NULL) {
                    if (read_server() < 0)
                        lost = 1;
                } else {
                    read_job(pj[k]);
                }
            }

        t = now_ms();                   /* the timer: checked every tick */
        for (k = 0; k < K; k++)
            if (jobs[k].used && jobs[k].reason == R_NONE && t >= jobs[k].deadline_ms)
                kill_job(&jobs[k], R_TIMEOUT);

        while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {   /* the reaper */
            struct job *j = find_pid(pid);
            if (j)
                finalize(j, status);
        }
    }

    if (lost)
        fprintf(stderr, "worker: server closed the connection\n");
    shutdown_all();
    printf("worker: bye\n");
    return 0;
}
