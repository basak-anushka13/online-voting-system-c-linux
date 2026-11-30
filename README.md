# C/Linux-first voting-system learning project

A C and Linux TCP voting-system demonstration. The core server, client and C integration tests use C, POSIX sockets and pthreads. Python is used only to generate synthetic test voters and automate protocol, persistence and load tests.

> **Scope:** this is a local learning/demo project, not a real election system. Use synthetic voter data only.

## 1. Requirements

On Ubuntu/Debian Linux, install the build tools and libraries:

```bash
sudo apt update
sudo apt install -y build-essential gcc make python3 libsqlite3-dev libssl-dev openssl
```

Clone the repository and enter its directory:

```bash
git clone https://github.com/basak-anushka13/online-voting-system-c-linux.git
cd online-voting-system-c-linux
```

If you already cloned it, update your local copy:

```bash
git pull origin main
```

## 2. Compile the project

Build the TCP server, TCP client and optional HTTP server:

```bash
make clean
make
```

The build creates these executables:

- `server` — C TCP voting server.
- `client` — C TCP command-line client.
- `web-server` — optional C HTTP/SQLite demo server (loopback backend).
- `tls-gateway` — OpenSSL TLS 1.2+ gateway for TCP or HTTP backend connections.

## 3. Run the automated tests first

Run the full test suite:

```bash
make test
```

This includes C integration tests, HTTP API tests, persistence/restart tests, TCP protocol tests, the 70-candidate/120-vote acceptance scenario, a 1,000-synthetic-voter load test and TLS gateway/certificate-validation tests.

You can also run individual test groups:

```bash
make test-c
make test-web
make test-persistence
make test-protocol
make test-scenario
make test-load
make test-tls
```

For a larger synthetic load test:

```bash
python3 tests/load_test.py --voters 5000 --workers 64
```

The load script starts its own server, uses a temporary data directory and deletes the synthetic test data when it exits. It does not overwrite your normal demo data.

## 4. Start a TCP voting poll

Open **Terminal 1**. Choose a port and create a one-hour poll window. The server expects Unix timestamps (seconds since 1 January 1970), so these commands calculate them automatically:

```bash
export VOTING_DATA_DIR="$PWD/demo-data"
export VOTING_ADMIN_TOKEN="DemoAdminToken-ChangeThis-123456"
OPEN=$(date +%s)
CLOSE=$((OPEN + 3600))
./server 8080 "$OPEN" "$CLOSE"
```

The TCP backend binds to `127.0.0.1` by default so external clients must use the TLS gateway below. Keep this terminal running. You should see a message similar to:

```text
Voting demo listening on 8080; poll [<open-time>,<close-time>]
```

The first run creates the `demo-data/` directory and seeds six example candidates:

| Candidate ID | Candidate | Constituency |
|---|---|---|
| C001 | Aarav Sharma | North |
| C002 | Meera Nair | North |
| C003 | Rohan Gupta | South |
| C004 | Isha Verma | South |
| C005 | Karan Singh | East |
| C006 | Ananya Das | West |

The poll is open only between the supplied opening and closing timestamps. Keep the server running while using the client.

## 5. Enable TLS and connect using the C client

For a local demonstration, create a self-signed certificate with both localhost names. Do not use this development certificate for a public deployment:

```bash
mkdir -p certs
openssl req -x509 -newkey rsa:2048 -nodes \
  -keyout certs/demo.key -out certs/demo.crt -days 365 \
  -subj "/CN=localhost" \
  -addext "subjectAltName=DNS:localhost,IP:127.0.0.1"
chmod 600 certs/demo.key
```

Open **Terminal 2** and start the TLS gateway. It accepts TLS connections and forwards decrypted traffic to the loopback-only TCP backend:

```bash
./tls-gateway 8443 127.0.0.1 8080 certs/demo.crt certs/demo.key
```

Open **Terminal 3** and connect with certificate verification enabled:

```bash
VOTING_TLS_CA=certs/demo.crt ./client localhost 8443
```

The client verifies the certificate chain and hostname before sending voter or admin data. It prints the negotiated TLS version. If `VOTING_TLS_CA` is not set, the client uses plaintext mode; use that only for local tests. The backend listens on loopback by default, preventing remote clients from bypassing the TLS gateway.

You should see `Connected` and the supported command list. Enter one command per line.

### 5.1 Register a synthetic voter

Example: an eligible voter aged 25 in the North constituency:

```text
REGISTER DEMO001 25 North Demo_Voter DEMO-DEMO001
```

Expected response:

```text
OK Registered and authenticated
```

Registration also authenticates the voter on that client connection.

The demo verification code format is `DEMO-<voter_id>`. For example, voter `DEMO001` uses `DEMO-DEMO001`. This is deliberately predictable mock data for testing; it is not Aadhaar, an OTP, or real identity verification.

### 5.2 List candidates

```text
CANDIDATES
```

The client prints the candidate list. A North voter can vote for C001 or C002; a South voter can vote for C003 or C004, and so on.

### 5.3 Cast a vote

The voter must select a candidate from their registered constituency. Include a unique request ID:

```text
VOTE C001 demo001-vote-request-001
```

Expected response begins with:

```text
OK Vote recorded RECEIPT=
```

Save the full receipt shown in the response. It is needed for the receipt-check demonstration.

### 5.4 Check participation and verify the receipt

```text
MYVOTE
VERIFY <paste-the-receipt-returned-by-the-server>
```

Expected participation response:

```text
RESULT participation=RECORDED
```

The receipt check returns its recorded status and cast timestamp without displaying the selected candidate.

### 5.5 Test that a second vote is rejected

Try a different request ID for the same voter:

```text
VOTE C002 demo001-vote-request-002
```

Expected: an error indicating that a duplicate vote was rejected. A retry using the **same** request ID and same candidate returns the original successful receipt rather than counting another vote.

### 5.6 Log in again after reconnecting

A new TCP client connection has a new login session. Use the registered details:

```text
AUTH DEMO001 25 North DEMO-DEMO001
MYVOTE
```

### 5.7 View poll status and totals

```text
STATUS
STATS
DASHBOARD
```

`STATUS` shows whether the poll is active and the configured time window. `STATS` and `DASHBOARD` show totals and candidate/region summaries.

### 5.8 End the client session

```text
QUIT
```

This closes the client connection. To stop the server, return to Terminal 1 and press `Ctrl+C`.

## 6. Add candidates as an administrator (optional)

The admin token must be set in the server terminal before starting the server. In a separate client connection, authenticate:

```text
ADMIN DemoAdminToken-ChangeThis-123456
```

Then add a candidate:

```text
CANDIDATE ADD C007 North New_Candidate
```

Candidate names may contain spaces; for example:

```text
CANDIDATE ADD C008 North New Candidate Name
```

Only candidates with zero recorded votes can be removed:

```text
CANDIDATE REMOVE C008
```

Do not expose the admin token or use this plaintext TCP demo over an untrusted network.

## 7. Where the data is stored

With `VOTING_DATA_DIR="$PWD/demo-data"`, the TCP server stores its files in `demo-data/`:

- `voters.csv` — registered synthetic voter records.
- `votes.csv` — recorded vote ledger, request IDs, receipts and cast timestamps.
- `candidates.txt` — candidate roster.
- `audit.log` — UTC audit events, voter reference, peer IP and event details.

To inspect the audit log:

```bash
cat demo-data/audit.log
```

To inspect aggregate vote totals, use `STATS` or `DASHBOARD` in the client. Do not edit the data files while the server is running.

**Reset only your local demo data:** stop the server first, then remove the demo directory. The next server start will create fresh data and seed the six initial candidates.

```bash
rm -rf demo-data
```

Only run that command if `demo-data/` contains disposable test data you want to delete.

## 8. Run the optional HTTP/SQLite demo server

The HTTP server is a separate executable from the TCP server. It requires a strong admin secret of 32–255 characters and binds to loopback by default:

```bash
export VOTING_ADMIN_TOKEN="Use-A-Different-Long-Random-Demo-Secret-123"
VOTING_BIND_ADDRESS=127.0.0.1 ./web-server 8081
```

In another terminal, expose the HTTP backend through the TLS gateway:

```bash
./tls-gateway 8444 127.0.0.1 8081 certs/demo.crt certs/demo.key
```

Open `https://localhost:8444` in your browser. Since this is a self-signed local certificate, trust/import `certs/demo.crt` in your browser for the demo. The gateway enforces TLS 1.2 or newer. Stop each process with `Ctrl+C`.

## 9. Data structures and design

- `Voter`: ID, name token, age, region/constituency, demo verification reference, verified flag and voted flag.
- `Candidate`: candidate ID, name, constituency and vote count.
- `Client`: socket descriptor and peer IP address.
- Fixed-capacity arrays hold up to 10,000 voters and 100 candidates. The demo uses linear lookup under a mutex. This keeps the C implementation understandable at this scale; a larger system should use indexed persistent storage.
- The TCP server uses POSIX sockets and a thread per client. It uses line-based commands, input-size checks, socket timeouts and a mutex around shared voting state.
- Vote and voter records are appended to local files and fsynced before acknowledgement. Request IDs support safe retries after reconnect/restart. Incomplete final records are trimmed during startup recovery.

## 10. Test coverage

The Python test scripts generate synthetic voters and exercise positive and negative cases: invalid age, invalid demo code, region mismatch, duplicate voting, invalid candidate, poll-window boundaries, extra hidden fields, oversized commands, fragmented TCP writes, interrupted connections, receipt verification, persistence/restart, crash-tail recovery and concurrent load.

The acceptance scenario verifies exactly 70 candidate records and 120 synthetic votes. The default load test verifies 1,000 synthetic registrations and votes, retries, duplicate rejection, receipts and totals.

## 11. Important demo limitations

- Age 18 is accepted because the voting age in India is 18 inclusive; age 17 is rejected.
- The deterministic `DEMO-<id>` value is only a mock verification step. It is NOT Aadhaar validation, not identity proof and not a secure OTP. No government identity service is integrated.
- Constituency is checked against the region supplied in this demo registry and the candidate roster. It is not independently verified against an official electoral roll.
- IP addresses are network diagnostics, not identity or residence verification.
- The TCP ledger stores voter ID and candidate choice together for audit/recovery, so it is not a secret-ballot implementation. The receipt does not make the ledger anonymous.
- The TCP and HTTP backend listeners bind to loopback by default. The optional TLS gateway provides TLS 1.2+ with server-certificate and hostname verification for the C TCP client; browsers verify the HTTPS gateway certificate. Use a CA-issued certificate for real deployments, keep private keys secret, and do not expose backend ports.
- The TLS gateway is a transport-security demonstration, not a substitute for a full production security review. The prototype is not failsafe, certified, legally valid or suitable for a real election.
