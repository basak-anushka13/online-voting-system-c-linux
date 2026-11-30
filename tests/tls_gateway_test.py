#!/usr/bin/env python3
"""Exercise TLS termination, certificate validation and bidirectional proxying."""
import os
import socket
import socketserver
import ssl
import subprocess
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


class EchoHandler(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.settimeout(5)
        while True:
            try:
                data = self.request.recv(16384)
            except (TimeoutError, OSError):
                return
            if not data:
                return
            self.request.sendall(data)


class EchoServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def wait_for_port(port, process):
    deadline = time.time() + 5
    while time.time() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"TLS gateway exited early with {process.returncode}")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("TLS gateway did not start listening")


def main():
    with tempfile.TemporaryDirectory(prefix="voting-tls-test-") as temp:
        cert = Path(temp) / "server.crt"
        key = Path(temp) / "server.key"
        subprocess.run(
            [
                "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                "-keyout", str(key), "-out", str(cert), "-days", "1",
                "-subj", "/CN=localhost",
                "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1",
            ],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

        upstream_port = free_port()
        gateway_port = free_port()
        upstream = EchoServer(("127.0.0.1", upstream_port), EchoHandler)
        threading.Thread(target=upstream.serve_forever, daemon=True).start()

        gateway = subprocess.Popen(
            [
                str(ROOT / "tls-gateway"), str(gateway_port),
                "127.0.0.1", str(upstream_port), str(cert), str(key),
            ],
            cwd=ROOT,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            text=True,
        )

        try:
            wait_for_port(gateway_port, gateway)
            context = ssl.create_default_context(cafile=str(cert))
            payload = (
                b"GET /tls-health HTTP/1.1\r\n"
                b"Host: localhost\r\n"
                b"Connection: keep-alive\r\n\r\n"
            )

            with socket.create_connection(("127.0.0.1", gateway_port), timeout=3) as raw:
                with context.wrap_socket(raw, server_hostname="localhost") as secure:
                    assert secure.version() in ("TLSv1.2", "TLSv1.3"), secure.version()
                    secure.sendall(payload)
                    received = bytearray()
                    while len(received) < len(payload):
                        chunk = secure.recv(len(payload) - len(received))
                        if not chunk:
                            break
                        received.extend(chunk)
                    assert bytes(received) == payload, (received, payload)

            # A trusted certificate must still be rejected for the wrong hostname.
            wrong_name_context = ssl.create_default_context(cafile=str(cert))
            try:
                with socket.create_connection(("127.0.0.1", gateway_port), timeout=3) as raw:
                    with wrong_name_context.wrap_socket(raw, server_hostname="not-localhost"):
                        raise AssertionError("TLS accepted a certificate for the wrong hostname")
            except ssl.SSLCertVerificationError:
                pass

            print("PASS: TLS 1.2+ handshake, trusted certificate, hostname validation and proxy relay")
        finally:
            gateway.terminate()
            try:
                gateway.wait(timeout=3)
            except subprocess.TimeoutExpired:
                gateway.kill()
                gateway.wait(timeout=3)
            upstream.shutdown()
            upstream.server_close()


if __name__ == "__main__":
    main()
