#!/usr/bin/env python3
"""Protocol validation, poll-window, receipt and TCP framing tests."""
from __future__ import annotations
import os, socket, subprocess, tempfile, time
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]

def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]

def start(port, data_dir, opened, closed):
    env=os.environ.copy(); env["VOTING_DATA_DIR"]=str(data_dir)
    p=subprocess.Popen([str(ROOT/"server"),str(port),str(opened),str(closed)],cwd=ROOT,env=env,stdout=subprocess.DEVNULL,stderr=subprocess.PIPE)
    for _ in range(100):
        if p.poll() is not None: raise RuntimeError("server exited during startup")
        try:
            with socket.create_connection(("127.0.0.1",port),timeout=.2): return p
        except OSError: time.sleep(.05)
    p.terminate(); raise TimeoutError("server startup timeout")

def read_line(sock):
    data=bytearray()
    while True:
        part=sock.recv(1)
        if not part:
            raise RuntimeError("server closed before newline")
        data.extend(part)
        if part==b"\\n":
            return data.decode().strip()

def cmd(s, value):
    s.sendall((value+"\\n").encode("ascii"))
    return read_line(s)

def main():
    now=int(time.time())
    with tempfile.TemporaryDirectory(prefix="voting-protocol-") as tmp:
        port=free_port(); data=Path(tmp)/"open"
        p=start(port,data,now-5,now+120)
        try:
            with socket.create_connection(("127.0.0.1",port),timeout=3) as s:
                assert cmd(s,"REGISTER AGE18 18 North Adult DEMO-AGE18").startswith("OK"), "18 is eligible (India voting age is 18)"
                assert cmd(s,"MYVOTE")=="RESULT participation=NOT_RECORDED"
                assert cmd(s,"REGISTER WRONGCODE 25 North Adult NOT-THE-CODE").startswith("ERROR")
                assert cmd(s,"REGISTER HIDDEN 25 North Adult DEMO-HIDDEN injected").startswith("ERROR")
                assert cmd(s,"VOTE C003") .startswith("ERROR"), "wrong constituency must be rejected"
                # Send one command in multiple TCP segments; TCP is a byte stream, not message-framed.
                s.sendall(b"VOTE "); time.sleep(.02); s.sendall(b"C001 proto-request-1\n")
                vote=s.makefile("rb",buffering=0).readline().decode().strip()
                assert vote.startswith("OK Vote recorded RECEIPT="), vote
                receipt=vote.split("RECEIPT=",1)[1]
                assert cmd(s,"MYVOTE")=="RESULT participation=RECORDED"
                assert "receipt_status=RECORDED" in cmd(s,"VERIFY "+receipt)
                assert cmd(s,"VERIFY "+"0"*32)=="RESULT receipt_status=NOT_FOUND"
                assert cmd(s,"VOTE C002 another-request").startswith("ERROR"), "one-vote rule"
                assert cmd(s,"VOTE C001 proto-request-1 hidden").startswith("ERROR"), "hidden trailing payload"
            # Oversized line is rejected and the connection is closed.
            with socket.create_connection(("127.0.0.1",port),timeout=3) as s:
                s.sendall(b"X"*2048+b"\n")
                assert s.makefile("rb",buffering=0).readline().startswith(b"ERROR Command too long")
        finally:
            p.terminate(); p.wait(timeout=5)
        # Poll closed before request: registration succeeds, vote is rejected.
        port=free_port(); p=start(port,Path(tmp)/"closed",now-120,now-60)
        try:
            with socket.create_connection(("127.0.0.1",port),timeout=3) as s:
                assert cmd(s,"REGISTER CLOSED1 30 North Voter DEMO-CLOSED1").startswith("OK")
                assert cmd(s,"VOTE C001 closed-request").startswith("ERROR Poll is not currently open")
        finally:
            p.terminate(); p.wait(timeout=5)
        # Invalid poll range must fail at startup.
        result=subprocess.run([str(ROOT/"server"),str(free_port()),str(now),str(now)],cwd=ROOT,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        assert result.returncode==2, result.returncode
    print("PASS: age boundary, demo identity code and constituency validation")
    print("PASS: fragmented TCP request, hidden fields and oversized frame rejection")
    print("PASS: random receipt verification and participation challenge status")
    print("PASS: closed poll rejection and invalid poll window startup validation")
    return 0
if __name__=="__main__":
    raise SystemExit(main())
