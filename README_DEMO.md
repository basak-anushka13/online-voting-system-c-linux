# HCL demo — C web voting prototype

The voter application and HTTP server are written in **C**. Python is used only for black-box automated tests. The browser UI and JSON API use SQLite transactions, password hashing (PBKDF2-HMAC-SHA256 via OpenSSL), poll windows, region matching, admin poll/candidate setup, dashboards, and audit events.

## Build and run

```sh
make clean
make
export VOTING_ADMIN_TOKEN='set-a-private-demo-token'
./web-server 8080
```

The database defaults to `data/voting_demo.sqlite3`; set `VOTING_DB` to override it. The initial poll is ID 1, with candidates C001–C006 in North/South/East/West and an initial 24-hour window.

For the presentation, use synthetic voter IDs such as `DEMO-ID-0001` and passwords of at least eight characters. Never enter real identity or voter data.

## Automated validation

```sh
make test
make test-web
make test-hardening
make load-test
```

`make test-hardening` exercises malformed input, duplicate/concurrent votes, restart recovery, and SQLite integrity. `make load-test` registers synthetic voters and casts synthetic ballots concurrently. The default load is configurable in `scripts/load_test.py`.

## Network and data behavior

The server uses one SQLite transaction for poll, eligibility, region, participation, and ballot checks. `participation(poll_id, voter_id)` is the database uniqueness boundary: retries cannot create a second ballot for the same voter and poll. A disconnect after commit is ambiguous; only a response or a later status check confirms the committed outcome.

Use UTC epoch values for poll windows. The system accepts `now >= opens_at && now < closes_at`; closing is therefore an exclusive boundary.

## Demo limitations

Identity and age are self-asserted; this is **not Aadhaar or government-ID verification**. The registration API rejects 12-digit numeric IDs and expects synthetic identifiers. The demo has no TLS, certified ballot secrecy, independent audit, hardened deployment, high availability, or election certification.

Do not expose it as a real voting service. Real election use requires independent legal, security, privacy, accessibility, infrastructure, and election-system review.
