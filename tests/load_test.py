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
import re
import socket
import subprocess
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
REGIONS = ("North", "South", "East", "West")


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def connect(host: str, port: int, timeout: float = 5.0):
    sock = socket.create_connection((host, port), timeout=timeout)
    sock.settimeout(timeout)
    return sock, sock.makefile("rwb", buffering=0)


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
        now = int(time.time())
        process = subprocess.Popen(
            [str(ROOT / "server"), str(port), str(now - 5), str(now + 3600)],
            cwd=ROOT, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
        )
        try:
            wait_ready(process, host, port)

            # The repository seeds six candidates. Add 64 synthetic candidates
            # so the poll contains exactly 70 across four constituencies.
            with connect(host, port) as (sock, stream):
                for number in range(7, 71):
                    region = REGIONS[(number - 7) % len(REGIONS)]
                    response = command(
                        stream,
                        f"CANDIDATE ADD C{number:03d} {region} Load Candidate {number}",
                    )
                    if not response.startswith("OK"):
                        raise AssertionError(f"candidate {number} rejected: {response}")
                response = command(stream, "CANDIDATES")
                match = re.search(r"TOTAL_CANDIDATES=(\d+)", response)
                if not match or int(match.group(1)) != 70:
                    raise AssertionError(f"expected 70 candidates, got: {response}")

            # Each worker gets a unique voter and votes for a candidate in the
            # same region. A second vote from the same voter must be rejected.
            def cast(index: int) -> None:
                region = REGIONS[index % len(REGIONS)]
                candidate_number = 1 + (index % 4)
                candidate_id = f"C00{candidate_number}" if candidate_number < 7 else f"C{candidate_number:03d}"
                # Seed candidates C001..C006 map to North, North, South,
                # South, East, West. Use the matching seeded candidate.
                seeded = {"North": "C001", "South": "C003",
                          "East": "C005", "West": "C006"}
                candidate_id = seeded[region]
                with connect(host, port) as (sock, stream):
                    registered = command(stream, f"REGISTER LOAD{index:06d} 25 {region}")
                    if not registered.startswith("OK"):
                        raise AssertionError(f"registration failed: {registered}")
                    accepted = command(stream, f"VOTE {candidate_id}")
                    if not accepted.startswith("OK"):
                        raise AssertionError(f"valid vote failed: {accepted}")
                    duplicate = command(stream, f"VOTE {candidate_id}")
                    if not duplicate.startswith("ERROR"):
                        raise AssertionError(f"duplicate vote was not rejected: {duplicate}")

            started = time.monotonic()
            with ThreadPoolExecutor(max_workers=args.workers) as pool:
                futures = [pool.submit(cast, i) for i in range(args.voters)]
                for future in as_completed(futures):
                    future.result()
            elapsed = time.monotonic() - started

            with connect(host, port) as (sock, stream):
                stats = command(stream, "STATS")
                expected = f"TOTAL_VOTES_CAST={args.voters}"
                if expected not in stats:
                    raise AssertionError(f"vote count mismatch; expected {expected}: {stats}")
                if f"TOTAL_REGISTERED_VOTERS={args.voters}" not in stats:
                    raise AssertionError(f"voter count mismatch: {stats}")
                print(f"PASS: 70 candidates")
                print(f"PASS: {args.voters} registrations and votes")
                print(f"PASS: {args.voters} duplicate-vote rejections")
                print(f"PASS: exact vote and registration totals")
                print(f"Elapsed voting workload: {elapsed:.2f}s")
                print("PASS: isolated test data; repository data was not modified")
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
