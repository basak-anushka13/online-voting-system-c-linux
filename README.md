# C/Linux-first voting-system learning project

A C and Linux TCP voting-system demonstration. The core server, client and C integration tests use C, POSIX sockets and pthreads. Python 3.9 is used only to generate synthetic test voters and automate protocol, persistence and load tests.

> **Scope:** this is a local learning/demo project, not a real election system. Use synthetic voter data only.

## 1. Requirements

On Ubuntu/Debian Linux, install the build tools and libraries:

```bash
sudo apt update
sudo apt install -y build-essential gcc make python3.9 libsqlite3-dev libssl-dev openssl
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



## Quick start — follow these steps in order

These are the only commands needed for a basic local demo. Use **two terminal windows**. Do not create certificates or start the TLS gateway for this local-only test.

### Step 1. Install packages (one time)

For Red Hat Enterprise Linux 9:

```bash
sudo dnf install -y gcc make python3.9 sqlite-devel openssl-devel
```

For Ubuntu:

```bash
sudo apt install -y gcc make python3.9 libsqlite3-dev libssl-dev
```

### Step 2. Get the project

Run these commands only if you have not downloaded the project yet:

```bash
git clone https://github.com/basak-anushka13/online-voting-system-c-linux.git
cd online-voting-system-c-linux
```

If the project folder already exists, just open a terminal in that folder. Do not clone it again.

### Step 3. Rebuild the programs

Type this command exactly:

```bash
make rebuild
```

This removes old compiled programs and builds fresh server and client executables from the current source. Wait until the terminal prompt returns. Do this after every update from GitHub.

### Step 4. Start the server — Terminal 1

In the first terminal, type:

```bash
make run-server
```

Wait for the message:

```text
Voting demo listening on 8080
```

**Leave this terminal open. Do not press Ctrl+C yet.**

### Step 5. Start the client — Terminal 2

Open a second terminal in the same project folder. Type:

```bash
make run-client
```

### Step 6. Try the demo

Type each line separately in the client:

```text
STATUS
DASHBOARD
CANDIDATES
REGISTER DEMO001 25 North Demo_Voter DEMO-DEMO001
MYVOTE
QUIT
```

A successful registration should reply:

```text
OK Registered and authenticated
```

The demo verification code is `DEMO-<voter_id>`. It is mock data, not Aadhaar verification or a real OTP.

### Step 7. Stop the server

After you finish using the client, go back to Terminal 1 and press **Ctrl+C**.

### Important notes

- Start the server first, then start the client. Both commands use port `8080`; do not mix in port `9090` for this quick start.
- This quick start uses an unencrypted localhost connection for learning only. Do not use it across a network.
- `make test` is optional and separate from running the demo. It runs the automated checks; use Python 3.9. The Makefile runs the test scripts with `python3.9`.
- For TLS, admin setup, optional HTTP server, and detailed test instructions, see the sections below.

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
python3.9 tests/load_test.py --voters 5000 --workers 64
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

## 5. TLS demo — short commands

Keep the normal TCP server running in **Terminal 1**:

```bash
make run-server
```

In **Terminal 2**, create a local demo certificate and start the TLS gateway:

```bash
make run-tls
```

In **Terminal 3**, connect using the verified TLS client:

```bash
make run-tls-client
```

You can now enter normal client commands such as `STATUS`, `CANDIDATES`, and `QUIT`. The certificate is created automatically the first time. These commands use a self-signed certificate for localhost testing only.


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

## 8. Optional HTTPS/HTTP demo — short commands

The HTTP demo uses port 8081, so it can run alongside the TCP demo on port 8080.

In **Terminal 1**, start the HTTP server:

```bash
make run-web
```

For this localhost demo, the Makefile supplies a demo-only admin token automatically. You can override it by setting `VOTING_ADMIN_TOKEN` before running the command.

In **Terminal 2**, start HTTPS:

```bash
make run-https
```

Open this address in your browser:

```text
https://localhost:8444
```

The `make run-https` command creates the local certificate automatically if needed. Because it is self-signed, your browser may show a certificate warning; this is expected for the local demo. Do not use these demo certificates for a public deployment. Stop each terminal with `Ctrl+C`.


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
