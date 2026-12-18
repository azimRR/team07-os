#define _GNU_SOURCE
#include "net.h"
#include <errno.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int ready(int fd, short event, int64_t deadline) {
    struct pollfd p = {.fd = fd, .events = event};
    for (;;) {
        int64_t left = deadline - now_ms();
        int rc = poll(&p, 1, left > 0 ? (int)left : 0);
        if (rc >= 0 || errno != EINTR) return rc;
    }
}

int tcp_connect(const char *host, const char *port) {
    struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *list;
    if (getaddrinfo(host, port, &hint, &list)) return -1;
    int fd = -1;
    for (struct addrinfo *a = list; a; a = a->ai_next) {
        fd = socket(a->ai_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0) continue;
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) break;
        if (errno == EINPROGRESS && ready(fd, POLLOUT, now_ms() + 1500) > 0) {
            int error = 0;
            socklen_t len = sizeof error;
            if (!getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) && !error) break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(list);
    return fd;
}

int tcp_listen(const char *port) {
    struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM,
                            .ai_flags = AI_PASSIVE | AI_NUMERICSERV};
    struct addrinfo *a;
    if (getaddrinfo(NULL, port, &hint, &a)) return -1;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd >= 0) {
        int yes = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes) ||
            bind(fd, a->ai_addr, a->ai_addrlen) || listen(fd, 64)) {
            int saved = errno;
            close(fd);
            errno = saved;
            fd = -1;
        }
    }
    freeaddrinfo(a);
    return fd;
}

static int fill(int fd, Reader *r, int64_t deadline) {
    if (r->pos < r->len) return 1;
    for (;;) {
        ssize_t n = recv(fd, r->bytes, sizeof r->bytes, MSG_DONTWAIT);
        if (n > 0) { r->pos = 0; r->len = (size_t)n; return 1; }
        if (!n) return -1;
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return -1;
        int rc = ready(fd, POLLIN, deadline);
        if (rc <= 0) return rc;
        if (now_ms() > deadline) return 0;
    }
}

int read_line(int fd, Reader *r, int ms) {
    int64_t deadline = now_ms() + ms;
    for (;;) {
        int rc = fill(fd, r, deadline);
        if (rc != 1) return rc;
        unsigned char *start = r->bytes + r->pos;
        unsigned char *end = memchr(start, '\n', r->len - r->pos);
        size_t n = end ? (size_t)(end - start) : r->len - r->pos;
        if (memchr(start, '\0', n) || r->used + n >= LINE_MAX_BYTES) return -1;
        if (r->cap <= r->used + n) {
            size_t cap = r->cap ? r->cap * 2 : 256;
            while (cap <= r->used + n) cap *= 2;
            char *larger = realloc(r->line, cap);
            if (!larger) return -1;
            r->line = larger; r->cap = cap;
        }
        memcpy(r->line + r->used, start, n);
        r->used += n;
        r->pos += n + (end != NULL);
        if (end) { r->line[r->used] = 0; r->used = 0; return 1; }
        if (now_ms() > deadline) return 0;
    }
}

ssize_t read_bytes(int fd, Reader *r, void *buf, size_t n, int ms) {
    int64_t deadline = now_ms() + ms;
    size_t done = 0;
    while (done < n) {
        if (fill(fd, r, deadline) != 1) return -1;
        size_t chunk = r->len - r->pos;
        if (chunk > n - done) chunk = n - done;
        memcpy((char *)buf + done, r->bytes + r->pos, chunk);
        r->pos += chunk; done += chunk;
    }
    return (ssize_t)done;
}

int send_bytes(int fd, const void *buf, size_t n, int ms) {
    int64_t deadline = now_ms() + ms;
    while (n) {
        ssize_t rc = send(fd, buf, n, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (rc > 0) { buf = (const char *)buf + rc; n -= (size_t)rc; continue; }
        if (rc == 0) return -1;
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return -1;
        if (ready(fd, POLLOUT, deadline) <= 0 || now_ms() >= deadline) return -1;
    }
    return 0;
}

int send_line(int fd, const char *line, int ms) {
    return send_bytes(fd, line, strlen(line), ms) || send_bytes(fd, "\n", 1, ms) ? -1 : 0;
}

char *hex_encode(const void *buf, size_t n) {
    static const char digits[] = "0123456789abcdef";
    const unsigned char *raw = buf;
    if (!n) return strdup("-");
    char *s = malloc(n * 2 + 1);
    if (!s) return NULL;
    for (size_t i = 0; i < n; i++) {
        s[2*i] = digits[raw[i] >> 4];
        s[2*i+1] = digits[raw[i] & 15];
    }
    s[2*n] = 0;
    return s;
}

static int nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

ssize_t hex_decode(const char *s, void *out, size_t cap) {
    if (strcmp(s, "-") == 0) return 0;
    size_t n = strlen(s);
    if ((n & 1) || n / 2 > cap) return -1;
    for (size_t i = 0; i < n; i += 2) {
        int a = nibble(s[i]), b = nibble(s[i+1]);
        if (a < 0 || b < 0) return -1;
        ((unsigned char *)out)[i/2] = (unsigned char)(a * 16 + b);
    }
    return (ssize_t)(n / 2);
}

int number(const char *s, int lo, int hi, int *out) {
    if (!s || !*s || strspn(s, "0123456789") != strlen(s)) return 0;
    errno = 0;
    long n = strtol(s, NULL, 10);
    if (errno || n < lo || n > hi) return 0;
    *out = (int)n;
    return 1;
}

int write_all(int fd, const void *buf, size_t n) {
    while (n) {
        ssize_t wrote = write(fd, buf, n);
        if (wrote < 0 && errno == EINTR) continue;
        if (wrote <= 0) return -1;
        buf = (const char *)buf + wrote;
        n -= (size_t)wrote;
    }
    return 0;
}

const char *session_token(void) {
    const char *token = getenv("OS_JOB_TOKEN");
    if (!token || !*token) return "-";
    size_t len = strlen(token);
    if (len < 16 || len > TOKEN_MAX ||
        strspn(token, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != len)
        return NULL;
    return token;
}
