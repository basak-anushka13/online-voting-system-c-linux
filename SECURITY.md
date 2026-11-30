# Design and security notes

This is a C/Linux networking learning demo, not a real election system.

## Data model

- `Voter`: synthetic voter ID, name token, age, constituency/region, demo verification reference, verified flag and voted flag.
- `Candidate`: ID, name, constituency and aggregate count.
- `Client`: socket descriptor and peer IP.
- Fixed arrays are used for up to 10,000 voters and 100 candidates; lookup is linear and protected by a mutex. A production-scale implementation would need indexed persistent storage.
- Persistent files: `voters.csv`, `votes.csv`, `audit.log` under `VOTING_DATA_DIR`. Append records are fsynced before acknowledging registration/votes.

## Implemented demo controls

- Poll open/close Unix epoch window; startup rejects non-positive or inverted ranges.
- Age >= 18 is required (18 is inclusive in India; 17 is rejected).
- Candidate region must match the voter registry region.
- Registration/login use a synthetic `DEMO-<voter_id>` code to demonstrate a verification field. This is deterministic mock data, not a real OTP, Aadhaar check, identity proof or electoral-roll lookup.
- One vote per registered voter is enforced under the process mutex.
- Client-supplied request IDs make TCP vote retries idempotent across reconnects and clean restarts. Reuse of a request ID with a different candidate is rejected.
- Each accepted vote receives a random 128-bit receipt. `VERIFY <receipt>` confirms the receipt and cast epoch without disclosing the candidate; authenticated `MYVOTE` reports only whether participation is recorded.
- Audit events include UTC timestamps and peer IP. IP is diagnostic metadata only; it does not establish identity or constituency.
- TCP sockets have receive/send timeouts; command parsing rejects unexpected trailing fields and overlong lines.
- Python scripts generate synthetic voter datasets and exercise positive, negative, concurrency, persistence, retry, receipt, framing and poll-window scenarios.

## Run tests

```sh
make test
make test-scenario
python3 tests/load_test.py --voters 5000 --workers 64
```

## Known limitations

- The demo code is predictable and user-derivable. It does not authenticate a real voter. No Aadhaar number is collected or validated, and no government identity API is called.
- Region is supplied during demo registration, not proven against a trusted voter roll.
- TCP and HTTP are plaintext; the TCP admin token can be observed on the network. TLS is required before use beyond an isolated local demo.
- TCP `votes.csv` directly links voter IDs to candidate choices. The receipt and separate audit log do not provide cryptographic ballot secrecy.
- Audit logs are operational logs, not tamper-proof or independently certified.
- fsync and retry IDs improve local recovery but do not protect against disk loss, corruption, partial filesystem failures, multi-host races or malicious administrators.
- No high availability, independent election audit, legal certification or real-election controls are provided.

Never use real Aadhaar numbers, real voter data or this prototype to conduct an election.