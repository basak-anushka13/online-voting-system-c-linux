CC ?= gcc
PYTHON ?= python3.9
CFLAGS ?= -D_GNU_SOURCE -std=c11 -Wall -Wextra -Wpedantic -O2 -pthread -Iinclude -include stdarg.h
LDLIBS ?= -pthread
WEB_LIBS ?= -lsqlite3 -lcrypto
TLS_LIBS ?= -lssl -lcrypto

.PHONY: all clean rebuild test test-c test-web test-persistence test-load test-protocol test-scenario test-tls test-client demo-cert run-server run-client run-web run-tls run-tls-client run-https

all: server client web-server tls-gateway

server: src/server.c include/voting_common.h
	$(CC) $(CFLAGS) src/server.c $(LDLIBS) -o $@

client: src/client.c include/voting_common.h
	$(CC) $(CFLAGS) src/client.c $(LDLIBS) $(TLS_LIBS) -o $@

# Keep the web server in sync with compiler flags and force the required feature
# declaration even when the environment supplies its own CFLAGS.
web-server: Makefile src/web_server.c
	$(CC) $(CFLAGS) -D_GNU_SOURCE src/web_server.c $(LDLIBS) $(WEB_LIBS) -o $@

tls-gateway: src/tls_gateway.c
	$(CC) $(CFLAGS) src/tls_gateway.c $(LDLIBS) $(TLS_LIBS) -o $@

integration-test: tests/integration_test.c include/voting_common.h
	$(CC) $(CFLAGS) tests/integration_test.c $(LDLIBS) -o $@

test-c: all integration-test
	sh ./scripts/test.sh

test-web: web-server
	$(PYTHON) ./scripts/test_web.py

test-persistence: server
	$(PYTHON) ./tests/persistence_test.py

test-protocol: server
	$(PYTHON) ./tests/protocol_test.py

test-load: server
	$(PYTHON) ./tests/load_test.py --voters 1000

# Explicit project acceptance scenario: 70 candidates and 120 synthetic votes.
test-scenario: server
	$(PYTHON) ./tests/load_test.py --voters 120 --workers 16

test-tls: tls-gateway
	$(PYTHON) ./tests/tls_gateway_test.py

test-client: all
	$(PYTHON) ./tests/client_integration_test.py

test: test-c test-web test-persistence test-protocol test-scenario test-load test-tls test-client

run-server: server
	./server 8080

run-client: client
	./client 127.0.0.1 8080

run-web: web-server
	VOTING_ADMIN_TOKEN="${VOTING_ADMIN_TOKEN:-LocalDemoAdminToken-ChangeThis-123456789}" VOTING_BIND_ADDRESS=127.0.0.1 ./web-server 8081

demo-cert:
	mkdir -p certs
	@if [ ! -f certs/demo.crt ] || [ ! -f certs/demo.key ]; then openssl req -x509 -newkey rsa:2048 -nodes -keyout certs/demo.key -out certs/demo.crt -days 365 -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost,IP:127.0.0.1"; chmod 600 certs/demo.key; fi

run-tls: tls-gateway demo-cert
	./tls-gateway 8443 127.0.0.1 8080 certs/demo.crt certs/demo.key

run-tls-client: client demo-cert
	VOTING_TLS_CA=certs/demo.crt ./client localhost 8443

run-https: tls-gateway demo-cert
	./tls-gateway 8444 127.0.0.1 8081 certs/demo.crt certs/demo.key

rebuild: clean all

clean:
	rm -f server client web-server tls-gateway integration-test web-server-asan
