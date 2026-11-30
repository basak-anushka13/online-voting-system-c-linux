# C/Linux-first voting-system learning project

A C and Linux TCP voting-system demonstration. The core server, client and C integration tests use C, POSIX sockets and pthreads. Python is used only to generate synthetic test voters and automate protocol, persistence and load tests.

## Build and run

```sh
make
make test
make test-scenario       # 70 candidates and 120 synthetic voters/votes
make test-load           # 1,000 synthetic voters
python3 tests/load_test.py --voters 5000 --workers 64
```

Start a demo poll. The open and close values are Unix timestamps; the close time must be after the open time.

```sh
./server 8080 <poll_open_epoch> <poll_close_epoch>
./client 127.0.0.1 8080
```

## TCP demo commands

- `REGISTER <id> <age> <region> <name_token> <demo_code>`
- `AUTH <id> <age> <region> <demo_code>`
- `CANDIDATES`
- `VOTE <candidate_id> <request_id>`
- `MYVOTE` — authenticated voter can check whether their participation is recorded, without seeing the candidate.
- `VERIFY <receipt>` — check a receipt and its cast timestamp without returning the candidate choice.
- `STATUS`, `STATS`, `DASHBOARD`, `REPORT`, `QUIT`

Synthetic example (the demo code is deliberately not a government credential):

```text
REGISTER DEMO001 25 North Demo_Voter DEMO-DEMO001
AUTH DEMO001 25 North DEMO-DEMO001
CANDIDATES
VOTE C001 client-request-0001
MYVOTE
VERIFY <receipt-returned-by-VOTE>
```

Candidate changes require `ADMIN <token>` first, then `CANDIDATE ADD <id> <region> <name>` or `CANDIDATE REMOVE <id>`. Set `VOTING_ADMIN_TOKEN` to a randomly generated secret before starting the server.

## Data structures and storage

- `Voter`: ID, name token, age, region/constituency, demo verification reference, verified flag and voted flag.
- `Candidate`: candidate ID, name, constituency and vote count.
- `Client`: socket descriptor and peer IP address.
- Fixed-capacity arrays hold up to 10,000 voters and 100 candidates. The demo uses linear lookup under a mutex; this is simple and appropriate for the sample scale, but a hash index or database index is better for larger registries.
- `voters.csv` persists voter registry fields; `votes.csv` stores the vote ledger, request ID, receipt and cast epoch; `audit.log` stores UTC event time, voter reference, peer IP and event detail. Files are created under `VOTING_DATA_DIR` (default `data/`) with restrictive permissions.
- The server fsyncs registration/vote appends before acknowledging them, rolls back a failed append, and trims an incomplete final record after an interrupted write before accepting new records. Same request ID + same voter/candidate returns the same receipt after a reconnect/restart. Reusing a request ID for a different candidate is rejected.
- The receipt check confirms that a receipt exists and the voter can query their own participation state. It does not prove a real person's identity or prove that a person did not vote if they have lost their receipt.

## Test coverage

`make test` runs C integration, HTTP API, persistence/restart, protocol validation and synthetic load tests. The Python load generator creates fake voters across four constituencies, verifies exactly 70 candidate records, checks the total vote count, duplicate rejection, same-request retries, receipts and participation status. Tests use temporary directories and synthetic IDs only. Protocol tests include fragmented TCP writes, extra hidden fields, oversized lines, incorrect demo codes, region mismatch, age boundary, invalid/closed poll windows and receipt verification.

## Important demo limitations

Age 18 is accepted because the voting age in India is 18 inclusive; age 17 is rejected. Constituency eligibility is checked against the region in this demo registry and candidate roster. The demo registration code is deterministic (`DEMO-<id>`) and is only a mock verification step. It is NOT Aadhaar validation, not identity proof and not a secure OTP. The voter still supplies their region at registration; there is no trusted electoral-roll provider configured.

The TCP ledger stores voter ID and candidate choice together for audit/recovery, so it is not a secret-ballot implementation. The receipt is a random 128-bit value, but this does not make the vote ledger anonymous. IP addresses are network diagnostics, not identity or residence verification. TCP and HTTP are unencrypted; do not expose them to the internet or use real voter data. The prototype is not failsafe, certified, legally valid or suitable for a real election.