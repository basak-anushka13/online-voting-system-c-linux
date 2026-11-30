CC ?= gcc
CFLAGS ?= -D_GNU_SOURCE -std=c11 -Wall -Wextra -Wpedantic -O2 -pthread -Iinclude -include stdarg.h
LDLIBS ?= -pthread
WEB_LIBS ?= -lsqlite3 -lcrypto

.PHONY: all clean test test-c test-web test-persistence test-load test-protocol test-scenario run-server run-client run-web

all: server client web-server

server: src/server.c include/voting_common.h
	$(CC) $(CFLAGS) src/server.c $(LDLIBS) -o $@

client: src/client.c include/voting_common.h
	$(CC) $(CFLAGS) src/client.c $(LDLIBS) -o $@

# Keep the web server in sync with compiler flags and force the required feature
# declaration even when the environment supplies its own CFLAGS.
web-server: Makefile src/web_server.c
	$(CC) $(CFLAGS) -D_GNU_SOURCE src/web_server.c $(LDLIBS) $(WEB_LIBS) -o $@

integration-test: tests/integration_test.c include/voting_common.h
	$(CC) $(CFLAGS) tests/integration_test.c $(LDLIBS) -o $@

test-c: all integration-test
	sh ./scripts/test.sh

test-web: web-server
	python3 ./scripts/test_web.py

test-persistence: server
	python3 ./tests/persistence_test.py

test-protocol: server
	python3 ./tests/protocol_test.py

test-load: server
	python3 ./tests/load_test.py --voters 1000

# Explicit project acceptance scenario: 70 candidates and 120 synthetic votes.
test-scenario: server
	python3 ./tests/load_test.py --voters 120 --workers 16

test: test-c test-web test-persistence test-protocol test-scenario test-load

run-server: server
	./server 8080

run-client: client
	./client 127.0.0.1 8080

run-web: web-server
	./web-server 8080

clean:
	rm -f server client web-server integration-test web-server-asan
