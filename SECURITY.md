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
- Automated checks: `tests/test_system.py` tests registration, login failure, age, duplicate voting, region restrictions, concurrent clients, counters, network reconnection, and response time.

## Limitations (not a real election system)

This is a single-poll, single-process demonstration. The sample voter ID is not a verified government identity, and no Aadhaar service is contacted or stored. The line protocol is not encrypted or authenticated over TLS. Candidate data is compiled into the source. It does not provide a production database, replicated/high-availability deployment, distributed locking, cryptographic ballot secrecy, independent audit, or legally valid election controls. The audit log is operational logging, not a tamper-proof election record. Do not use it to run a real election or collect real identity data.

For a real system, consult election/security experts and applicable laws, use independent certification and audits, and never treat an ID number or this prototype's registration flow as proof of identity.

## Development branch hardening

The TCP candidate add/remove commands require successful per-connection `ADMIN <token>` authentication. Without a non-empty `VOTING_ADMIN_TOKEN` environment variable, administrative mutations remain disabled. Connection audit events record peer IP addresses and timestamps. The new synthetic load and restart tests use temporary data directories and must not be supplied real voter information.
