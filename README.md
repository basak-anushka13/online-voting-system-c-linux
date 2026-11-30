# C/Linux-first voting-system learning project

The application, TCP server/client and C integration harness are written in C. Python is used only for isolated persistence/load regression tests and the HTTP API test harness. Build with GCC, POSIX threads, OpenSSL and SQLite development libraries.

## Build and test

```sh
make
make test\n# Optional larger synthetic TCP load run\npython3 tests/load_test.py --voters 5000
```

`make test` runs the C TCP integration tests, HTTP API tests, a clean-restart persistence test and a synthetic concurrent load test. Test servers use temporary data directories; the repository's normal demo data is not modified.

## Run

```sh
./server 8080 [poll_open_epoch] [poll_close_epoch]
./client 127.0.0.1 8080
```

Commands: `REGISTER <id> <age> <region>`, `AUTH <id> <age> <region>`, `CANDIDATES`, `VOTE <candidate_id> [request_id]`, `STATUS`, `STATS`, `DASHBOARD`, `REPORT`, `QUIT`. Candidate roster changes require `ADMIN <token>` first, then `CANDIDATE ADD ...` or `CANDIDATE REMOVE ...`. Set `VOTING_ADMIN_TOKEN` to a randomly generated secret of at least 32 characters before starting either server. The HTTP server refuses to start without it; TCP candidate administration remains disabled without it.

REGISTER DEMO-ID-001 30 North
AUTH DEMO-ID-001 30 North
CANDIDATES
CANDIDATE ADD C007 North Priya Kumar
CANDIDATES
CANDIDATE REMOVE C007
CANDIDATES
VOTE C001
STATUS
QUIT

The prototype demonstrates Linux TCP sockets, pthread-per-client concurrency, mutex-protected vote state, append-only persistent records, `fsync`, UTC audit logs with peer IP on each event, and per-connection admin authentication for candidate roster changes. A vote may include a client-generated request ID: retries with the same ID and same voter/candidate return the prior success, while reuse for another candidate is rejected. The request ID is stored in the durable ledger so this survives a restart. Vote audit events deliberately omit candidate choice, although the legacy vote ledger still links voter IDs to choices and therefore does not provide ballot secrecy. Candidate administration is disabled unless `VOTING_ADMIN_TOKEN` is configured. The TCP protocol and HTTP API are unencrypted in transit, so use only on a trusted local/demo network; do not expose them to the public internet. SQLite uses WAL plus FULL synchronous mode, and the HTTP vote path checks secure receipt generation and transaction commit results. It is not suitable for real elections: it does not verify Aadhaar or other government identity, use TLS, provide ballot secrecy, or deliver high availability, multi-poll administration, or certified tamper-proof audit. Do not enter real voter data.
