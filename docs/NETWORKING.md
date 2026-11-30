# Linux Networking Concepts Used

- IPv4 TCP socket lifecycle: `socket`, `setsockopt`, `bind`, `listen`, `accept`, `connect`, `send`, and `recv`.
- Per-connection pthreads with detached thread cleanup.
- Mutexes protect shared voter records, candidate counts, totals, and active/peak connection metrics.
- Append-only, file-backed records are synchronized with `fsync` before a successful vote response.
- SIGINT/SIGTERM handling provides graceful accept-loop shutdown.
- Python's standard-library socket client exercises the line-oriented TCP protocol.

Compile with `make`; run `make test`.

- Peer IPv4/IPv6 addresses are captured at accept time and written to timestamped operational connection audit events.
- TCP candidate roster mutations require a per-connection `ADMIN <token>` authentication step. The server disables this feature unless `VOTING_ADMIN_TOKEN` is configured.
- Vote audit events record acceptance without including the candidate ID. The legacy vote ledger still contains voter/candidate pairs, so it does not provide ballot secrecy.
- The TCP line protocol is plaintext. The admin token and voter data are not encrypted in transit; restrict this demo to a trusted local network.
- `tests/load_test.py` generates synthetic registrations and concurrent votes in a temporary data directory. `tests/persistence_test.py` verifies restart recovery without touching normal demo data.
