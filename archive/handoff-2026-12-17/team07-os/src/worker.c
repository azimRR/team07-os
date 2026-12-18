#define _GNU_SOURCE
#include "net.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Values shared with the server result message. */
enum { DONE = 2, TIMEOUT, SIGNALLED, CANCELLED };
typedef struct {
    int id, status, reason, reaped;
    pid_t pid;
    FILE *output;
    int64_t deadline;
} Slot;
static Slot slots[SLOT_MAX];
static volatile sig_atomic_t stop;
static void term(int sig) { (void)sig; stop = 1; }

static int result(int fd, Slot *s, int ms) {
    int state, detail = 0;
    if (s->reason) { state = s->reason; if (state == SIGNALLED) detail = SIGKILL; }
    else if (WIFEXITED(s->status)) { state = DONE; detail = WEXITSTATUS(s->status); }
    else { state = SIGNALLED; detail = WTERMSIG(s->status); }

    char *hex = NULL, *line = NULL;
    if (s->output) {
        unsigned char *buf = malloc(OUTPUT_MAX);
        if (!buf) return -1;
        rewind(s->output);
        size_t n = fread(buf, 1, OUTPUT_MAX, s->output);
        if (!ferror(s->output)) hex = hex_encode(buf, n);
        free(buf);
    } else hex = strdup("-");
    int rc = -1;
    if (hex && asprintf(&line, "RESULT %d %d %d %s", s->id, state, detail, hex) >= 0)
        rc = send_line(fd, line, ms);
    free(line);
    free(hex);
    return rc;
}

static void finish(Slot *s) {
    if (s->output) fclose(s->output);
    *s = (Slot){0};
}

static int start_job(int fd, Slot *s, int id, int limit, const char *hex) {
    char command[COMMAND_MAX + 1];
    ssize_t n = hex_decode(hex, command, COMMAND_MAX);
    if (n <= 0 || memchr(command, 0, (size_t)n)) return -1;
    command[n] = 0;
    s->id = id;
    s->output = tmpfile();
    if (!s->output || fcntl(fileno(s->output), F_SETFD, FD_CLOEXEC) < 0) goto failed;
    pid_t pid = fork();
    if (pid < 0) goto failed;
    if (pid == 0) {
        if (setpgid(0, 0)) _exit(126);
        int out = fileno(s->output);
        int in = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (in < 0 || dup2(in, STDIN_FILENO) < 0 || dup2(out, STDOUT_FILENO) < 0 ||
            dup2(out, STDERR_FILENO) < 0) _exit(126);
        if (in > STDERR_FILENO) close(in);
        struct rlimit output = {.rlim_cur = OUTPUT_MAX, .rlim_max = OUTPUT_MAX};
        if (setrlimit(RLIMIT_FSIZE, &output)) _exit(126);
        /* Avoid inheriting authentication or other environment secrets. */
        char *const env[] = {"PATH=/usr/bin:/bin", "LC_ALL=C", NULL};
        char *const args[] = {"sh", "-c", command, NULL};
        execve("/bin/sh", args, env);
        _exit(127);
    }
    /* Do it in both processes so timeout or stop can safely target the group. */
    setpgid(pid, pid);
    s->pid = pid;
    s->deadline = now_ms() + (int64_t)limit * 1000;
    printf("worker: started job %d pid=%ld\n", id, (long)pid);
    return 0;
failed:
    perror("worker: start job");
    s->status = 127 << 8;
    int rc = result(fd, s, 250);
    finish(s);
    return rc;
}

static void stop_job(Slot *s, int reason) {
    if (!s->reason && !s->reaped) s->reason = reason;
    if (s->pid > 0) kill(-s->pid, SIGKILL);
}

/* Reap the shell and any children adopted by this subreaper in its group. */
static int poll_job(Slot *s) {
    if (!s->reaped) {
        pid_t n = waitpid(s->pid, &s->status, WNOHANG);
        if (n == 0) {
            if (!s->reason && now_ms() >= s->deadline) stop_job(s, TIMEOUT);
            return 0;
        }
        if (n < 0) return 0;
        s->reaped = 1;
        kill(-s->pid, SIGKILL); /* no detached job group left behind after shell exit */
    }
    for (;;) {
        int status;
        pid_t n = waitpid(-s->pid, &status, WNOHANG);
        if (n == 0) return 0;
        if (n < 0) return errno == ECHILD;
    }
}

static int command(int fd, char *line, int k) {
    char *verb = strsep(&line, " "), *id_s = strsep(&line, " ");
    int id, limit;
    if (!verb || !number(id_s, 1, INT_MAX, &id)) return -1;
    if (!strcmp(verb, "STOP") && !line) {
        for (int i = 0; i < k; i++) if (slots[i].id == id) stop_job(&slots[i], CANCELLED);
        return 0;
    }
    if (strcmp(verb, "RUN") || !number(strsep(&line, " "), 1, INT_MAX, &limit) || !line) return -1;
    for (int i = 0; i < k; i++) if (!slots[i].id) return start_job(fd, &slots[i], id, limit, line);
    return -1;
}

int main(int argc, char **argv) {
    int k = 1, port;
    const char *key = session_token();
    if ((argc != 3 && argc != 4) || !number(argv[2], 1, 65535, &port) || !key ||
        (argc == 4 && !number(argv[3], 1, SLOT_MAX, &k))) {
        fputs("usage: worker <server-host> <server-port> [K (1..64)]\n", stderr);
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct sigaction sa = {.sa_handler = term};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL);
    if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0)) { perror("worker: subreaper"); return 1; }
    /* Server and worker may be launched back-to-back. Give the listener a
       short, bounded chance to come up before treating refusal as final. */
    int fd = -1;
    int64_t startup_deadline = now_ms() + 1200;
    while (!stop) {
        fd = tcp_connect(argv[1], argv[2]);
        if (fd >= 0 || now_ms() >= startup_deadline) break;
        struct timespec pause = {.tv_nsec = 50 * 1000 * 1000};
        nanosleep(&pause, NULL);
    }
    if (fd < 0) { fprintf(stderr, "worker: cannot connect to %s:%s\n", argv[1], argv[2]); return 3; }
    Reader r = {0};
    char hello[TOKEN_MAX + 16];
    snprintf(hello, sizeof hello, "W %s %d", key, k);
    if (send_line(fd, hello, 1000) || read_line(fd, &r, 1200) != 1 || strcmp(r.line, "READY")) {
        fputs("worker: registration failed\n", stderr);
        free(r.line); close(fd); return 1;
    }
    printf("worker: connected to %s:%s, K=%d\n", argv[1], argv[2], k);
    int connected = 1;
    while (connected && !stop) {
        for (int i = 0; i < k; i++) {
            Slot *s = &slots[i];
            if (s->id && poll_job(s)) {
                if (result(fd, s, 250)) connected = 0;
                finish(s);
            }
        }
        if (!connected || stop) break;
        int rc = read_line(fd, &r, 15);
        if (rc < 0 || (rc == 1 && !stop && command(fd, r.line, k))) connected = 0;
    }
    for (int i = 0; i < k; i++) if (slots[i].id) stop_job(&slots[i], SIGNALLED);
    int64_t deadline = now_ms() + 1400;
    for (;;) {
        int pending = 0;
        for (int i = 0; i < k; i++) {
            Slot *s = &slots[i];
            if (!s->id) continue;
            if (poll_job(s)) {
                if (connected) {
                    int64_t left = deadline - now_ms();
                    if (left > 0 && result(fd, s, left > 30 ? 30 : (int)left)) connected = 0;
                }
                finish(s);
            } else pending = 1;
        }
        if (!pending || now_ms() >= deadline) break;
        struct timespec nap = {.tv_nsec = 5 * 1000 * 1000};
        nanosleep(&nap, NULL);
    }
    close(fd);
    free(r.line);
    puts("worker: shutdown");
    return 0;
}
