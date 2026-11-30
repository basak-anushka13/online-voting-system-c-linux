#define _POSIX_C_SOURCE 200809L
#include "voting_common.h"
#include <netdb.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef TEST_PORT
#define TEST_PORT "18080"
#endif
static const char *host = "127.0.0.1";
static const char *port = TEST_PORT;

static int connect_server(void) {
    struct addrinfo hints = {0}, *list = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &list) != 0) return -1;
    int fd = -1;
    for (struct addrinfo *p = list; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd >= 0 && connect(fd, p->ai_addr, p->ai_addrlen) == 0) break;
        if (fd >= 0) close(fd);
        fd = -1;
    }
    freeaddrinfo(list);
    return fd;
}

static int command(int fd, const char *text, char *response, size_t cap) {
    char line[256];
    int n = snprintf(line, sizeof line, "%s\n", text);
    if (n < 0 || (size_t)n >= sizeof line) return -1;
    size_t sent = 0;
    while (sent < (size_t)n) {
        ssize_t r = send(fd, line + sent, (size_t)n - sent, 0);
        if (r <= 0) return -1;
        sent += (size_t)r;
    }
    size_t used = 0;
    while (used + 1 < cap) {
        ssize_t r = recv(fd, response + used, 1, 0);
        if (r <= 0) return -1;
        if (response[used++] == '\n') break;
    }
    response[used] = '\0';
    return 0;
}

static void expect(int fd, const char *label, const char *cmd, const char *prefix) {
    char response[RESPONSE_SIZE];
    int rc = command(fd, cmd, response, sizeof response);
    if (rc != 0 || strncmp(response, prefix, strlen(prefix)) != 0) {
        fprintf(stderr, "FAIL %s: command=%s response=%s\n", label, cmd,
                rc == 0 ? response : "<connection failed>");
        exit(EXIT_FAILURE);
    }
    printf("PASS %s\n", label);
}

static int probe_server(void) {
    char response[RESPONSE_SIZE];
    int fd = connect_server();
    if (fd < 0) return 1;
    int rc = command(fd, "STATUS", response, sizeof response);
    close(fd);
    return rc != 0 || strncmp(response, "RESULT", 6) != 0;
}

#define WORKERS 24
static void *concurrent_voter(void *arg) {
    long id = (long)arg;
    char cmd[128], response[RESPONSE_SIZE];
    int fd = connect_server();
    if (fd < 0) return (void *)1;
    snprintf(cmd, sizeof cmd, "REGISTER ctest%ld 22 North Tester DEMO-ctest%ld", id, id);
    int failed = command(fd, cmd, response, sizeof response) != 0 || strncmp(response, "OK", 2) != 0;
    if (!failed) failed = command(fd, "VOTE C001", response, sizeof response) != 0 || strncmp(response, "OK", 2) != 0;
    close(fd);
    return failed ? (void *)1 : NULL;
}

int main(int argc, char **argv) {
    if (getenv("VOTING_TEST_PORT")) port = getenv("VOTING_TEST_PORT");
    if (argc == 2 && strcmp(argv[1], "--probe") == 0) return probe_server();

    int fd = connect_server();
    if (fd < 0) { fprintf(stderr, "Cannot connect to test server\n"); return EXIT_FAILURE; }
    expect(fd, "registration", "REGISTER ctest_adult 25 North Adult DEMO-ctest_adult", "OK");
    expect(fd, "eligible voter can vote", "VOTE C001 ctest-adult-request", "OK");
    expect(fd, "participation challenge status", "MYVOTE", "RESULT participation=RECORDED");
    expect(fd, "unexpected hidden network fields rejected", "VOTE C002 hidden-extra", "ERROR");
    expect(fd, "duplicate vote prevented", "VOTE C002 second-request", "ERROR");
    close(fd);

    fd = connect_server();
    if (fd < 0) return EXIT_FAILURE;
    expect(fd, "minor registration fixture", "REGISTER ctest_minor 17 South Minor DEMO-ctest_minor", "OK");
    expect(fd, "age restriction", "VOTE C003", "ERROR");
    expect(fd, "incorrect demo verification rejected", "REGISTER badverify 24 North Wrong WRONG-CODE", "ERROR");
    expect(fd, "extra registration payload rejected", "REGISTER extra 24 North Name DEMO-extra injected", "ERROR");
    close(fd);

    fd = connect_server();
    if (fd < 0) return EXIT_FAILURE;
    expect(fd, "region voter registration", "REGISTER ctest_region 30 North Region DEMO-ctest_region", "OK");
    expect(fd, "candidate region restriction", "VOTE C003", "ERROR");
    expect(fd, "same-region candidate allowed", "VOTE C002", "OK");
    close(fd);

    fd = connect_server();
    if (fd < 0) return EXIT_FAILURE;
    expect(fd, "login validation", "AUTH ctest_adult 25 North DEMO-ctest_adult", "OK");
    close(fd);

    pthread_t workers[WORKERS];
    for (long i = 0; i < WORKERS; ++i) {
        if (pthread_create(&workers[i], NULL, concurrent_voter, (void *)(i + 1))) {
            perror("pthread_create"); return EXIT_FAILURE;
        }
    }
    for (int i = 0; i < WORKERS; ++i) {
        void *result = NULL;
        pthread_join(workers[i], &result);
        if (result) { fprintf(stderr, "FAIL concurrent vote worker %d\n", i); return EXIT_FAILURE; }
    }
    puts("PASS concurrent voting");

    fd = connect_server();
    if (fd < 0) return EXIT_FAILURE;
    expect(fd, "client-server connectivity", "STATUS", "RESULT");
    close(fd);

    fd = connect_server();
    if (fd < 0) return EXIT_FAILURE;
    expect(fd, "dashboard availability", "DASHBOARD", "RESULT");
    close(fd);
    fd = connect_server();
    if (fd < 0) return EXIT_FAILURE;
    expect(fd, "candidate changes require admin", "CANDIDATE ADD CTEST North Test Candidate", "ERROR");
    expect(fd, "invalid admin token rejected", "ADMIN wrong-token", "ERROR");
    expect(fd, "valid admin token accepted", "ADMIN integration-test-admin-token", "OK");
    expect(fd, "admin can add candidate", "CANDIDATE ADD CTEST North Test Candidate", "OK");
    expect(fd, "admin can remove unused candidate", "CANDIDATE REMOVE CTEST", "OK");
    close(fd);

    puts("C integration tests passed");
    return EXIT_SUCCESS;
}
