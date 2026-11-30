#define _POSIX_C_SOURCE 200809L
#include "voting_common.h"
#include <netdb.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int read_line(int fd, SSL *ssl, char *out, size_t cap) {
    size_t used = 0;
    while (used + 1 < cap) {
        char ch;
        int n = ssl ? SSL_read(ssl, &ch, 1) : (int)recv(fd, &ch, 1, 0);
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
static int send_all(int fd, SSL *ssl, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = ssl ? SSL_write(ssl, buf + sent, (int)((len - sent) > 16384 ? 16384 : len - sent))
                    : (int)send(fd, buf + sent, len - sent, 0);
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
    SSL_CTX *tls_context = NULL;
    SSL *tls = NULL;
    const char *ca_file = getenv("VOTING_TLS_CA");

    if (ca_file && *ca_file) {
        tls_context = SSL_CTX_new(TLS_client_method());
        if (!tls_context) {
            ERR_print_errors_fp(stderr);
            close(fd);
            return 1;
        }
        SSL_CTX_set_min_proto_version(tls_context, TLS1_2_VERSION);
        SSL_CTX_set_verify(tls_context, SSL_VERIFY_PEER, NULL);
        if (SSL_CTX_load_verify_locations(tls_context, ca_file, NULL) != 1) {
            fprintf(stderr, "Could not load TLS CA certificate: %s\n", ca_file);
            ERR_print_errors_fp(stderr);
            SSL_CTX_free(tls_context);
            close(fd);
            return 1;
        }

        tls = SSL_new(tls_context);
        if (!tls) {
            ERR_print_errors_fp(stderr);
            SSL_CTX_free(tls_context);
            close(fd);
            return 1;
        }

        X509_VERIFY_PARAM *verify = SSL_get0_param(tls);
        struct in_addr ipv4;
        if (inet_pton(AF_INET, argv[1], &ipv4) == 1)
            X509_VERIFY_PARAM_set1_ip_asc(verify, argv[1]);
        else
            X509_VERIFY_PARAM_set1_host(verify, argv[1], 0);

        SSL_set_tlsext_host_name(tls, argv[1]);
        SSL_set_fd(tls, fd);

        if (SSL_connect(tls) != 1 || SSL_get_verify_result(tls) != X509_V_OK) {
            fprintf(stderr, "TLS handshake or certificate verification failed\n");
            ERR_print_errors_fp(stderr);
            SSL_free(tls);
            SSL_CTX_free(tls_context);
            close(fd);
            return 1;
        }
        fprintf(stderr, "TLS connected; certificate verified (TLS %s)\n", SSL_get_version(tls));
    } else {
        fprintf(
            stderr,
            "Connected without TLS (localhost/demo mode only). Set VOTING_TLS_CA to verify TLS.\n");
    }

    fprintf(stderr, "Commands: REGISTER, AUTH, ADMIN, CANDIDATES, CANDIDATE ADD/REMOVE "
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
        if (send_all(fd, tls, line, n) < 0) {
            perror("send");
            break;
        }
        int got = read_line(fd, tls, response, sizeof response);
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
                got = read_line(fd, tls, response, sizeof response);
                if (got <= 0) {
                    fprintf(stderr, "Incomplete candidate list from server\n");
                    if (tls) {
                        SSL_shutdown(tls);
                        SSL_free(tls);
                    }
                    if (tls_context)
                        SSL_CTX_free(tls_context);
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
                got = read_line(fd, tls, response, sizeof response);
                if (got <= 0) {
                    fprintf(stderr, "Incomplete report from server\n");
                    if (tls) {
                        SSL_shutdown(tls);
                        SSL_free(tls);
                    }
                    if (tls_context)
                        SSL_CTX_free(tls_context);
                    close(fd);
                    return 1;
                }
                fputs(response, stdout);
            }
        }
        if (!strncmp(line, "QUIT", 4))
            break;
    }
    if (tls) {
        SSL_shutdown(tls);
        SSL_free(tls);
    }
    if (tls_context)
        SSL_CTX_free(tls_context);
    close(fd);
    return 0;
}
