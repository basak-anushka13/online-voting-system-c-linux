#!/usr/bin/env python3
"""Test verified TLS, the C client, and HTTPS-style proxying."""
import os
import socket
import socketserver
import ssl
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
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


class DemoHttpHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        body = b"TLS HTTP OK"
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


class DemoHttpServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def wait_for_port(port, process):
    deadline = time.time() + 8
    while time.time() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"TLS gateway exited early with {process.returncode}")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("TLS gateway did not start listening")


def start_gateway(listen_port, upstream_port, cert, key):
    process = subprocess.Popen(
        [
            str(ROOT / "tls-gateway"), str(listen_port),
            "127.0.0.1", str(upstream_port), str(cert), str(key),
        ],
        cwd=ROOT,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
        text=True,
    )
    wait_for_port(listen_port, process)
    return process


def stop_process(process):
    if process is None:
        return
    process.terminate()
    try:
        process.wait(timeout=4)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=4)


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

        echo_upstream = EchoServer(("127.0.0.1", free_port()), EchoHandler)
        http_upstream = DemoHttpServer(("127.0.0.1", free_port()), DemoHttpHandler)
        threading.Thread(target=echo_upstream.serve_forever, daemon=True).start()
        threading.Thread(target=http_upstream.serve_forever, daemon=True).start()

        tcp_gateway = start_gateway(free_port(), echo_upstream.server_address[1], cert, key)
        http_gateway = start_gateway(free_port(), http_upstream.server_address[1], cert, key)

        try:
            context = ssl.create_default_context(cafile=str(cert))
            payload = b"PING\r\n"

            with socket.create_connection(("127.0.0.1", int(tcp_gateway.args[1])), timeout=3) as raw:
                with context.wrap_socket(raw, server_hostname="localhost") as secure:
                    assert secure.version() in ("TLSv1.2", "TLSv1.3"), secure.version()
                    secure.sendall(payload)
                    assert secure.recv(len(payload)) == payload

            # Exercise the repository's actual C client with certificate validation enabled.
            env = os.environ.copy()
            env["VOTING_TLS_CA"] = str(cert)
            client = subprocess.run(
                [str(ROOT / "client"), "localhost", str(tcp_gateway.args[1])],
                input="HELLO\nQUIT\n",
                text=True,
                capture_output=True,
                env=env,
                timeout=5,
                check=True,
            )
            assert "TLS connected; certificate verified" in client.stderr, client.stderr
            assert "HELLO" in client.stdout and "QUIT" in client.stdout, client.stdout

            # A trusted certificate must still be rejected for the wrong hostname.
            wrong_name_context = ssl.create_default_context(cafile=str(cert))
            try:
                with socket.create_connection(("127.0.0.1", int(tcp_gateway.args[1])), timeout=3) as raw:
                    with wrong_name_context.wrap_socket(raw, server_hostname="not-localhost"):
                        raise AssertionError("TLS accepted a certificate for the wrong hostname")
            except ssl.SSLCertVerificationError:
                pass

            # Exercise an actual HTTP request over the TLS gateway.
            with socket.create_connection(("127.0.0.1", int(http_gateway.args[1])), timeout=3) as raw:
                with context.wrap_socket(raw, server_hostname="localhost") as secure:
                    secure.sendall(
                        b"GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"
                    )
                    response = bytearray()
                    while True:
                        chunk = secure.recv(4096)
                        if not chunk:
                            break
                        response.extend(chunk)
            assert b"200 OK" in response and b"TLS HTTP OK" in response, response

            print("PASS: TLS 1.2+, trusted certificate and hostname validation")
            print("PASS: C client verifies TLS before sending commands")
            print("PASS: HTTP request and response are proxied over TLS")
        finally:
            stop_process(tcp_gateway)
            stop_process(http_gateway)
            echo_upstream.shutdown()
            http_upstream.shutdown()
            echo_upstream.server_close()
            http_upstream.server_close()


if __name__ == "__main__":
    main()
