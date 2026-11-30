#!/usr/bin/env python3
"""Verify voter and vote records survive a clean TCP server restart."""
from __future__ import annotations

import os
import socket
import subprocess
import tempfile
import time
from contextlib import contextmanager
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


@contextmanager
def session(port: int):
    sock = socket.create_connection(("127.0.0.1", port), timeout=3)
    sock.settimeout(3)
    stream = sock.makefile("rwb", buffering=0)
    try:
        yield stream
    finally:
        stream.close()
        sock.close()


def command(stream, text: str) -> str:
    stream.write((text + "\n").encode("ascii"))
    result = stream.readline()
    if not result:
        raise RuntimeError(f"no response for {text}")
    return result.decode().strip()


def start_server(port: int, env: dict[str, str], opened: int, closed: int):
    proc = subprocess.Popen(
        [str(ROOT / "server"), str(port), str(opened), str(closed)],
        cwd=ROOT, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
    )
    for _ in range(100):
        if proc.poll() is not None:
            raise RuntimeError("server exited during startup")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return proc
        except OSError:
            time.sleep(0.05)
    proc.terminate()
    raise TimeoutError("server startup timed out")


def stop_server(proc: subprocess.Popen) -> None:
    proc.terminate()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)


def main() -> int:
    port = free_port()
    now = int(time.time())
    with tempfile.TemporaryDirectory(prefix="voting-persistence-") as temp:
        env = os.environ.copy()
        env["VOTING_DATA_DIR"] = str(Path(temp) / "isolated-data")
        first = start_server(port, env, now - 5, now + 600)
        try:
            with session(port) as stream:
                assert command(stream, "REGISTER PERSISTENCE-TEST 32 North").startswith("OK")
                assert command(stream, "VOTE C001 retry-req-0001").startswith("OK")
        finally:
            stop_server(first)

        second = start_server(port, env, now - 5, now + 600)
        try:
            with session(port) as stream:
                assert command(stream, "AUTH PERSISTENCE-TEST 32 North").startswith("OK")
                assert command(stream, "VOTE C001 retry-req-0001").startswith("OK Vote already recorded"), "same request must return prior success"\n                assert command(stream, "VOTE C002 retry-req-0001").startswith("ERROR"), "request ID reuse with another candidate must fail"\n                assert command(stream, "VOTE C001 another-req-0002").startswith("ERROR"), "new request must not permit second vote"
                stats = command(stream, "STATS")
                assert "TOTAL_VOTES_CAST=1" in stats, stats
                assert "TOTAL_REGISTERED_VOTERS=1" in stats, stats
            print("PASS: voter registration survives restart")
            print("PASS: recorded vote survives restart")
            print("PASS: same request ID safely returns original success after restart")\n            print("PASS: request ID cannot be reused for a different candidate")\n            print("PASS: new request ID cannot bypass one-vote rule")
            print("PASS: totals remain consistent after restart")\n            audit = (Path(env["VOTING_DATA_DIR"]) / "audit.log").read_text()\n            assert "event=vote" in audit and "ip=127.0.0.1" in audit and "retry-req-0001" in audit\n            print("PASS: UTC audit records include peer IP and vote request ID")
        finally:
            stop_server(second)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
