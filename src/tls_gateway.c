#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#define RELAY_BUFFER 16384

typedef struct {
    int client_fd;
    int listen_port;
    char upstream_host[256];
    char upstream_port[16];
    SSL_CTX *tls_context;
} Client;

static volatile sig_atomic_t stopping;
static int listen_fd = -1;

static void close_fd(int *fd) {
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

static int send_all(int fd, const unsigned char *data, size_t length) {
    size_t sent = 0;

    while (sent < length) {
        ssize_t count = send(fd, data + sent, length - sent, 0);

        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return -1;

        sent += (size_t)count;
    }

    return 0;
}

static int ssl_write_all(SSL *ssl, const unsigned char *data, size_t length) {
    size_t sent = 0;

    while (sent < length) {
        int count = SSL_write(ssl, data + sent,
                              (int)((length - sent) > 16384 ? 16384 : length - sent));

        if (count <= 0)
            return -1;

        sent += (size_t)count;
    }

    return 0;
}

static int connect_upstream(const char *host, const char *port) {
    struct addrinfo hints = {0};
    struct addrinfo *addresses = NULL;
    int fd = -1;

    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    int rc = getaddrinfo(host, port, &hints, &addresses);
    if (rc != 0) {
        fprintf(stderr, "upstream lookup: %s\n", gai_strerror(rc));
        return -1;
    }

    for (struct addrinfo *entry = addresses; entry; entry = entry->ai_next) {
        fd = socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (fd >= 0 && connect(fd, entry->ai_addr, entry->ai_addrlen) == 0)
            break;

        close_fd(&fd);
    }

    freeaddrinfo(addresses);
    return fd;
}

static void relay_connection(SSL *ssl, int upstream_fd) {
    unsigned char buffer[RELAY_BUFFER];

    while (!stopping) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(upstream_fd, &readable);
        FD_SET(SSL_get_fd(ssl), &readable);

        int max_fd = upstream_fd > SSL_get_fd(ssl) ? upstream_fd : SSL_get_fd(ssl);
        struct timeval timeout = {.tv_sec = 30, .tv_usec = 0};

        int tls_pending = SSL_pending(ssl) > 0;
        int ready = tls_pending ? 1 : select(max_fd + 1, &readable, NULL, NULL, &timeout);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (ready == 0)
            break;

        if (tls_pending || FD_ISSET(SSL_get_fd(ssl), &readable)) {
            int count = SSL_read(ssl, buffer, sizeof buffer);
            if (count <= 0)
                break;
            if (send_all(upstream_fd, buffer, (size_t)count) != 0)
                break;
        }

        if (FD_ISSET(upstream_fd, &readable)) {
            ssize_t count = recv(upstream_fd, buffer, sizeof buffer, 0);
            if (count <= 0)
                break;
            if (ssl_write_all(ssl, buffer, (size_t)count) != 0)
                break;
        }
    }
}

static void *client_thread(void *argument) {
    Client *client = argument;
    int client_fd = client->client_fd;
    SSL_CTX *context = client->tls_context;
    char host[sizeof client->upstream_host];
    char port[sizeof client->upstream_port];

    snprintf(host, sizeof host, "%s", client->upstream_host);
    snprintf(port, sizeof port, "%s", client->upstream_port);
    free(client);

    SSL *ssl = SSL_new(context);
    if (!ssl) {
        close(client_fd);
        return NULL;
    }

    SSL_set_fd(ssl, client_fd);

    if (SSL_accept(ssl) != 1) {
        ERR_print_errors_fp(stderr);
        SSL_free(ssl);
        close(client_fd);
        return NULL;
    }

    int upstream_fd = connect_upstream(host, port);
    if (upstream_fd < 0) {
        fprintf(stderr, "could not connect to upstream %s:%s\n", host, port);
        SSL_shutdown(ssl);
        SSL_free(ssl);
        close(client_fd);
        return NULL;
    }

    relay_connection(ssl, upstream_fd);

    shutdown(upstream_fd, SHUT_RDWR);
    close(upstream_fd);
    SSL_shutdown(ssl);
    SSL_free(ssl);
    close(client_fd);
    return NULL;
}

static void stop_server(int signal_number) {
    (void)signal_number;
    stopping = 1;
    if (listen_fd >= 0)
        close(listen_fd);
}

int main(int argc, char **argv) {
    if (argc != 6) {
        fprintf(stderr,
                "Usage: %s <listen-port> <upstream-host> <upstream-port> <certificate.pem> <key.pem>\n",
                argv[0]);
        return 2;
    }

    int port = atoi(argv[1]);
    if (port < 1 || port > 65535 || atoi(argv[3]) < 1 || atoi(argv[3]) > 65535) {
        fprintf(stderr, "invalid port number\n");
        return 2;
    }

    SSL_CTX *context = SSL_CTX_new(TLS_server_method());
    if (!context) {
        ERR_print_errors_fp(stderr);
        return 1;
    }

    SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
    SSL_CTX_set_options(context, SSL_OP_NO_COMPRESSION);

    if (SSL_CTX_use_certificate_chain_file(context, argv[4]) != 1 ||
        SSL_CTX_use_PrivateKey_file(context, argv[5], SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_check_private_key(context) != 1) {
        ERR_print_errors_fp(stderr);
        SSL_CTX_free(context);
        return 1;
    }

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        SSL_CTX_free(context);
        return 1;
    }

    int reuse = 1;
    (void)setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);

    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((unsigned short)port);

    if (bind(listen_fd, (struct sockaddr *)&address, sizeof address) != 0 ||
        listen(listen_fd, 128) != 0) {
        perror("bind/listen");
        close_fd(&listen_fd);
        SSL_CTX_free(context);
        return 1;
    }

    signal(SIGINT, stop_server);
    signal(SIGTERM, stop_server);
    signal(SIGPIPE, SIG_IGN);

    fprintf(stderr, "TLS gateway listening on %d; forwarding to %s:%s (TLS 1.2+)\n",
            port, argv[2], argv[3]);

    while (!stopping) {
        int fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) {
            if (stopping || errno == EINTR)
                break;
            perror("accept");
            continue;
        }

        Client *client = calloc(1, sizeof *client);
        if (!client) {
            close(fd);
            continue;
        }

        client->client_fd = fd;
        client->tls_context = context;
        snprintf(client->upstream_host, sizeof client->upstream_host, "%s", argv[2]);
        snprintf(client->upstream_port, sizeof client->upstream_port, "%s", argv[3]);

        pthread_t thread;
        if (pthread_create(&thread, NULL, client_thread, client) != 0) {
            close(fd);
            free(client);
            continue;
        }

        pthread_detach(thread);
    }

    close_fd(&listen_fd);
    SSL_CTX_free(context);
    return 0;
}
