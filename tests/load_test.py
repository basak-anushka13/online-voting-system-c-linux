#!/usr/bin/env python3
"""Isolated TCP load/validation test for the C voting server.

Build first with `make`, then run:
    python3 tests/load_test.py
    python3 tests/load_test.py --voters 5000

The script starts its own server with a temporary data directory. It never
uses the repository's normal data/ files and deletes test records on exit.
Only synthetic voter IDs are generated.
"""
from __future__ import annotations

import argparse
import os
import socket
import subprocess
import tempfile
import time
from contextlib import contextmanager
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
REGIONS = ("North", "South", "East", "West")
SEEDED_CANDIDATES = {
    "North": "C001", "South": "C003", "East": "C005", "West": "C006"
}


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


@contextmanager
def connect(host: str, port: int, timeout: float = 5.0):
    sock = socket.create_connection((host, port), timeout=timeout)
    sock.settimeout(timeout)
    stream = sock.makefile("rwb", buffering=0)
    try:
        yield sock, stream
    finally:
        stream.close()
        sock.close()


def command(stream, value: str) -> str:
    stream.write((value + "\n").encode("ascii"))
    response = stream.readline()
    if not response:
        raise RuntimeError(f"server closed connection during: {value}")
    return response.decode("utf-8", errors="replace").strip()


def wait_ready(process: subprocess.Popen, host: str, port: int) -> None:
    for _ in range(100):
        if process.poll() is not None:
            raise RuntimeError("server exited before becoming ready")
        try:
            with socket.create_connection((host, port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.05)
    raise TimeoutError("server did not become ready")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--voters", type=int, default=1000,
                        help="number of synthetic eligible voters (default: 1000)")
    parser.add_argument("--workers", type=int, default=32,
                        help="concurrent client workers (default: 32)")
    args = parser.parse_args()
    if not 1 <= args.voters <= 9000 or not 1 <= args.workers <= 128:
        parser.error("--voters must be 1..9000 and --workers must be 1..128")

    host, port = "127.0.0.1", free_port()
    with tempfile.TemporaryDirectory(prefix="voting-load-") as temp_dir:
        env = os.environ.copy()
        env["VOTING_DATA_DIR"] = str(Path(temp_dir) / "data")
        env["VOTING_ADMIN_TOKEN"] = "load-test-admin-token"
        now = int(time.time())
        process = subprocess.Popen(
            [str(ROOT / "server"), str(port), str(now - 5), str(now + 3600)],
            cwd=ROOT, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
        )
        try:
            wait_ready(process, host, port)
            # Six seeded candidates plus 64 synthetic candidates = 70.
            with connect(host, port) as (_, stream):
                admin = command(stream, "ADMIN load-test-admin-token")
                if not admin.startswith("OK"):
                    raise AssertionError(f"admin authentication failed: {admin}")
                for number in range(7, 71):
                    region = REGIONS[(number - 7) % len(REGIONS)]
                    response = command(
                        stream,
                        f"CANDIDATE ADD C{number:03d} {region} Load Candidate {number}",
                    )
                    if not response.startswith("OK"):
                        raise AssertionError(f"candidate {number} rejected: {response}")
            def cast(index: int) -> None:
                region = REGIONS[index % len(REGIONS)]
                candidate_id = SEEDED_CANDIDATES[region]
                with connect(host, port) as (_, stream):
                    registered = command(stream, f"REGISTER LOAD{index:06d} 25 {region} Voter{index:06d} DEMO-LOAD{index:06d}")
                    if not registered.startswith("OK"):
                        raise AssertionError(f"registration failed: {registered}")
                    request_id = f"load-request-{index:06d}"
                    accepted = command(stream, f"VOTE {candidate_id} {request_id}")
                    if not accepted.startswith("OK"):
                        raise AssertionError(f"valid vote failed: {accepted}")
                    retry = command(stream, f"VOTE {candidate_id} {request_id}")
                    if not retry.startswith("OK Vote already recorded"):
                        raise AssertionError(f"same-request retry failed: {retry}")
                    duplicate = command(stream, f"VOTE {candidate_id} new-{request_id}")
                    if not duplicate.startswith("ERROR"):
                        raise AssertionError(f"new request bypassed one-vote rule: {duplicate}")
                    receipt = accepted.split("RECEIPT=", 1)[1]
                    verified = command(stream, f"VERIFY {receipt}")
                    if "receipt_status=RECORDED" not in verified:
                        raise AssertionError(f"receipt verification failed: {verified}")
                    if "participation=RECORDED" not in command(stream, "MYVOTE"):
                        raise AssertionError("voter participation status was not recorded")

            started = time.monotonic()
            with ThreadPoolExecutor(max_workers=args.workers) as pool:
                futures = [pool.submit(cast, i) for i in range(args.voters)]
                for future in as_completed(futures):
                    future.result()
            elapsed = time.monotonic() - started

            with connect(host, port) as (_, stream):
                roster = command(stream, "CANDIDATES")
                if "TOTAL_CANDIDATES=70" not in roster:
                    raise AssertionError(f"expected exactly 70 candidates, got: {roster}")
                candidate_rows = [stream.readline().decode("utf-8", errors="replace").strip()
                                  for _ in range(70)]
                if any(not line.startswith("CANDIDATE ") for line in candidate_rows):
                    raise AssertionError("server did not return 70 candidate records")
                stats = command(stream, "STATS")
                if f"TOTAL_VOTES_CAST={args.voters}" not in stats:
                    raise AssertionError(f"vote count mismatch: {stats}")
                if f"TOTAL_REGISTERED_VOTERS={args.voters}" not in stats:
                    raise AssertionError(f"voter count mismatch: {stats}")
                print("PASS: exactly 70 candidates (verified from server response)")
                print(f"PASS: {args.voters} synthetic registrations and votes")
                print(f"PASS: {args.voters} retry acknowledgements and duplicate-vote rejections")
                print(f"PASS: {args.voters} independently checked demo receipts and participation records")
                print("PASS: exact registration and vote totals")
                print(f"Elapsed voting workload: {elapsed:.2f}s")
                print("PASS: isolated temporary data; normal repository data untouched")
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
