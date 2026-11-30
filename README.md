# C/Linux-first voting-system learning project

The production/demo application and full integration test harness are written in C. Python is not used by the server or client; `tests/smoke.py` is an optional, tiny connectivity check only. Build and run the complete test suite with GCC, POSIX threads, and shell scripts.

## Build and test

```sh
make
make test
```

`make test` starts the C server in an isolated temporary data directory and runs `tests/integration_test.c`, covering voter registration, eligibility, duplicate-vote rejection, region boundaries, concurrent clients, dashboard availability, and client/server connectivity. Python is not required for build or test.

## Run

```sh
./server 8080 [poll_open_epoch] [poll_close_epoch]
./client 127.0.0.1 8080
```

Commands: `REGISTER <id> <age> <region>`, `AUTH <id> <age> <region>`, `CANDIDATES`, `VOTE <candidate_id>`, `STATUS`, `STATS`, `DASHBOARD`, `REPORT`, `QUIT`. Candidate roster changes require `ADMIN <token>` first, then `CANDIDATE ADD ...` or `CANDIDATE REMOVE ...`. Set `VOTING_ADMIN_TOKEN` to a strong secret before starting the server; without it, candidate administration is disabled.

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

The prototype demonstrates Linux TCP sockets, pthread-per-client concurrency, mutex-protected vote state, append-only persistent records, `fsync`, audit logs, and per-connection admin authentication for candidate roster changes. Candidate administration is disabled unless `VOTING_ADMIN_TOKEN` is configured. The TCP protocol is unencrypted, so use only on a trusted local/demo network; do not expose it to the public internet. It is not suitable for real elections: it does not verify Aadhaar or other government identity, use TLS, provide ballot secrecy, or deliver high availability, multi-poll administration, or certified tamper-proof audit. Do not enter real voter data.
