# Design and security notes

This repository is a learning project about Linux sockets, TCP client/server architecture, pthread concurrency, critical sections, file-backed state, audit logging, and automated tests.

## Requirement coverage

- Voter registration and login: `REGISTER` persists a demo voter; `AUTH` checks the supplied ID, age, and region against that registry.
- Eligibility and single vote: age >= 18 is checked at voting time, and the vote ledger plus mutex-protected voter state prevents repeat voting.
- Poll hours: opening/closing Unix epoch timestamps are server command-line arguments; votes are accepted only in the inclusive active interval.
- Regions and candidates: demo candidates are defined in `src/server.c`; a voter can vote only for a candidate in their registered region.
- Counts, participation, analytics: `STATS`, `DASHBOARD`, and `REPORT` include total/active/closed poll counts, registered voters, turnout, candidate totals, region totals/turnout, and live/peak connected clients. After closure they include winner, runner-up, and other candidates.
- Concurrency and consistency: one pthread per client, shared state protected by a mutex, and vote records are appended and fsynced before in-memory counters are updated.
- Audit and persistence: voter registrations, votes, and audit records are stored under `VOTING_DATA_DIR` (default `data/`). Voter and vote records are reloaded at startup.
- Automated checks: C integration tests, HTTP API tests, persistence/restart tests, synthetic concurrent load tests, and a dedicated 70-candidate/120-vote acceptance scenario.
- Retry safety: TCP `VOTE <candidate_id> <request_id>` persists the request ID with the vote; same-request retries return the prior success after reconnect/restart, and conflicting reuse is rejected.
- Audit: operational events include UTC timestamps and the TCP peer IP observed for that connection. IP is diagnostic metadata, not proof of identity or constituency.

## Hardening update\n\n- The HTTP demo now refuses to start unless `VOTING_ADMIN_TOKEN` is configured with 32-255 characters. Use a randomly generated secret and keep it out of source control.\n- SQLite is configured for WAL mode with `synchronous=FULL`; secure random generation is checked for session and ballot receipts, and vote commit failures are reported instead of acknowledged.\n- The synthetic TCP load test verifies the complete returned candidate roster contains exactly 70 entries and now runs 1,000 synthetic voters in `make test-load`. The test is configurable up to 9,000 voters.\n- The HTTP regression suite restarts the web process against the same SQLite file, verifies the vote count survives, and checks that a second vote is still rejected.\n\n## Limitations (not a real election system)

This is a single-poll, single-process demonstration. The sample voter ID is not a verified government identity, and no Aadhaar service is contacted or stored. The TCP line protocol and HTTP API are not encrypted with TLS. The TCP request-ID retry mechanism improves client recovery but does not protect against storage corruption, disk loss, or multi-server races. The TCP admin token is sent in clear text. Candidate data is compiled into the source. It does not provide a production database, replicated/high-availability deployment, distributed locking, cryptographic ballot secrecy, independent audit, or legally valid election controls. The HTTP demo stores voter participation separately from ballot choices, but shared timestamps and operational metadata mean this is not a cryptographic anonymity guarantee. TCP `votes.csv` still directly associates voter IDs with candidate choices. The audit log is operational logging, not a tamper-proof election record. Do not use it to run a real election or collect real identity data.

For a real system, consult election/security experts and applicable laws, use independent certification and audits, and never treat an ID number or this prototype's registration flow as proof of identity.

## Development branch hardening

The TCP candidate add/remove commands require successful per-connection `ADMIN <token>` authentication. Without a non-empty `VOTING_ADMIN_TOKEN` environment variable, administrative mutations remain disabled. Connection audit events record peer IP addresses and timestamps. The new synthetic load and restart tests use temporary data directories and must not be supplied real voter information.
