#define _POSIX_C_SOURCE 200809L
#include "net.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int usage(void) {
    fputs("usage: client <host> <port> submit <command> <timeout> [priority]\n"
          "       client <host> <port> status|cancel|fetch <id>\n", stderr);
    return 1;
}

int main(int argc, char **argv) {
    int port, limit, pri = 0;
    const char *key = session_token();
    if (argc < 5 || !number(argv[2], 1, 65535, &port) || !key) return usage();
    char request[2 * COMMAND_MAX + TOKEN_MAX + 128];
    int fetch = !strcmp(argv[3], "fetch");
    if (!strcmp(argv[3], "submit")) {
        size_t n = strlen(argv[4]);
        if ((argc != 6 && argc != 7) || !n || n > COMMAND_MAX ||
            !number(argv[5], 1, INT_MAX, &limit) ||
            (argc == 7 && !number(argv[6], 0, 9, &pri))) return usage();
        char *hex = hex_encode(argv[4], n);
        if (!hex) return 1;
        snprintf(request, sizeof request, "C %s SUB %d %d %s", key, limit, pri, hex);
        free(hex);
    } else {
        const char *verb = !strcmp(argv[3], "status") ? "STATUS" :
                           !strcmp(argv[3], "cancel") ? "CANCEL" : fetch ? "FETCH" : NULL;
        if (!verb || argc != 5 || strlen(argv[4]) > 48 ||
            strpbrk(argv[4], " \r\n\t")) return usage();
        snprintf(request, sizeof request, "C %s %s %s", key, verb, argv[4]);
    }
    int fd = tcp_connect(argv[1], argv[2]);
    if (fd < 0) {
        fprintf(stderr, "client: cannot connect to %s:%s\n", argv[1], argv[2]);
        return 3;
    }
    Reader r = {0};
    int rc = 3;
    if (!send_line(fd, request, 1000) && read_line(fd, &r, 2500) == 1) {
        if (!strncmp(r.line, "DATA ", 5) && fetch) {
            int n;
            if (number(r.line + 5, 0, OUTPUT_MAX, &n)) {
                unsigned char *buf = n ? malloc((size_t)n) : NULL;
                if (!n || (buf && read_bytes(fd, &r, buf, (size_t)n, 2000) == n &&
                           !write_all(STDOUT_FILENO, buf, (size_t)n))) rc = 0;
                free(buf);
            }
        } else if (strlen(r.line) >= 4 && !strncmp(r.line, "R ", 2) &&
                   r.line[2] >= '0' && r.line[2] <= '2' && r.line[3] == ' ') {
            rc = r.line[2] - '0';
            FILE *out = fetch && rc == 1 ? stderr : stdout;
            fprintf(out, "%s\n", r.line + 4);
        }
    }
    if (rc == 3) fputs("client: incomplete reply\n", stderr);
    free(r.line);
    close(fd);
    return rc;
}
