#ifndef NET_H
#define NET_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define COMMAND_MAX 1900
#define OUTPUT_MAX (256 * 1024)
#define LINE_MAX_BYTES (2 * OUTPUT_MAX + 256)
#define SLOT_MAX 64
#define TOKEN_MAX 96

typedef struct {
    unsigned char bytes[8192];
    size_t pos, len;
    char *line;
    size_t used, cap;
} Reader;

int64_t now_ms(void);
int tcp_connect(const char *host, const char *port);
int tcp_listen(const char *port);
/* Read one line. 1 line, 0 deadline, -1 closed/failed. Partial lines persist. */
int read_line(int fd, Reader *r, int ms);
ssize_t read_bytes(int fd, Reader *r, void *buf, size_t n, int ms);
int send_bytes(int fd, const void *buf, size_t n, int ms);
int send_line(int fd, const char *line, int ms);
char *hex_encode(const void *buf, size_t n);
ssize_t hex_decode(const char *s, void *out, size_t cap);
int number(const char *str, int lo, int hi, int *out);
int write_all(int fd, const void *buf, size_t n);
/* A per-run key is optional on loopback and required for non-loopback peers. */
const char *session_token(void);
#endif
