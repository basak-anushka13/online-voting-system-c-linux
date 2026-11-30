#define _POSIX_C_SOURCE 200809L
#include "voting_common.h"
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int read_line(int fd, char *out, size_t cap) {
    size_t used = 0;
    while (used + 1 < cap) {
        char ch;
        ssize_t n = recv(fd, &ch, 1, 0);
        if (n <= 0)
            return used ? 0 : -1;
        out[used++] = ch;
        if (ch == '\n')
            break;
    }
    out[used] = '\0';
    return (int)used;
}
static long field_value(const char *line, const char *key) {
    const char *p = strstr(line, key);
    if (!p)
        return -1;
    p += strlen(key);
    char *end = NULL;
    long value = strtol(p, &end, 10);
    return end == p ? -1 : value;
}
static int send_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0)
            return -1;
        sent += (size_t)n;
    }
    return 0;
}
int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <host> <port>\n", argv[0]);
        return 2;
    }
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(argv[1], argv[2], &hints, &res);
    if (rc) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(rc));
        return 1;
    }
    int fd = -1;
    for (struct addrinfo *p = res; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd >= 0 && connect(fd, p->ai_addr, p->ai_addrlen) == 0)
            break;
        if (fd >= 0)
            close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        perror("connect");
        return 1;
    }
    fprintf(stderr, "Connected. Commands: REGISTER, AUTH, ADMIN, CANDIDATES, CANDIDATE ADD/REMOVE "
                    "(admin), VOTE, MYVOTE, VERIFY, STATUS, STATS, DASHBOARD, REPORT, QUIT\n");
    char line[BUFFER_SIZE], response[RESPONSE_SIZE];
    while (fgets(line, sizeof line, stdin)) {
        size_t n = strlen(line);
        if (!n)
            continue;
        if (line[n - 1] != '\n') {
            fprintf(stderr, "Command too long\n");
            break;
        }
        if (send_all(fd, line, n) < 0) {
            perror("send");
            break;
        }
        int got = read_line(fd, response, sizeof response);
        if (got <= 0) {
            fprintf(stderr, "Server disconnected\n");
            break;
        }
        fputs(response, stdout);
        if (!strncmp(line, "CANDIDATES", 10) &&
            (line[10] == '\n' || line[10] == ' ' || line[10] == '\r')) {
            long count = field_value(response, "TOTAL_CANDIDATES=");
            if (count < 0 || count > MAX_CANDIDATES) {
                fprintf(stderr, "Invalid candidate list response\n");
                break;
            }
            for (long i = 0; i < count; i++) {
                got = read_line(fd, response, sizeof response);
                if (got <= 0) {
                    fprintf(stderr, "Incomplete candidate list from server\n");
                    close(fd);
                    return 1;
                }
                fputs(response, stdout);
            }
        } else if (!strncmp(line, "STATS", 5) || !strncmp(line, "DASHBOARD", 9) ||
                   !strncmp(line, "REPORT", 6)) {
            long candidates = field_value(response, "TOTAL_CANDIDATES=");
            long regions = field_value(response, "TOTAL_REGIONS=");
            long closed = field_value(response, "CLOSED_POLLS=");
            if (candidates < 0 || candidates > MAX_CANDIDATES || regions < 0 ||
                regions > MAX_VOTERS || closed < 0) {
                fprintf(stderr, "Invalid report header\n");
                break;
            }
            long remaining = candidates + regions + (closed ? candidates : 1);
            for (long i = 0; i < remaining; i++) {
                got = read_line(fd, response, sizeof response);
                if (got <= 0) {
                    fprintf(stderr, "Incomplete report from server\n");
                    close(fd);
                    return 1;
                }
                fputs(response, stdout);
            }
        }
        if (!strncmp(line, "QUIT", 4))
            break;
    }
    close(fd);
    return 0;
}
