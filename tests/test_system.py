import os
import socket
import subprocess
import tempfile
import threading
import time
import unittest
from concurrent.futures import ThreadPoolExecutor

HOST = "127.0.0.1"
PORT = 18080


class ServerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="voting-test-")
        env = os.environ.copy()
        env["VOTING_DATA_DIR"] = cls.tmp.name
        now = int(time.time())
        cls.process = subprocess.Popen(["./server", str(PORT), str(now - 5), str(now + 600)], env=env,
                                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        for _ in range(50):
            try:
                with socket.create_connection((HOST, PORT), timeout=0.1):
                    break
            except OSError:
                time.sleep(0.1)
        else:
            raise RuntimeError("server did not start")

    @classmethod
    def tearDownClass(cls):
        cls.process.terminate()
        cls.process.wait(timeout=4)
        cls.tmp.cleanup()

    def session(self):
        sock = socket.create_connection((HOST, PORT), timeout=3)
        sock.settimeout(3)
        return sock, sock.makefile("rwb", buffering=0)

    def send(self, stream, cmd):
        stream.write((cmd + "\n").encode())
        # Multi-line reports continue until an idle timeout; use a short timeout to delimit.
        stream.flush()
        return stream.readline().decode().strip()

    def test_registration_login_age_and_region(self):
        s, f = self.session()
        self.assertTrue(self.send(f, "REGISTER adult1 25 North Adult DEMO-adult1").startswith("OK"))
        self.assertTrue(self.send(f, "VOTE C001").startswith("OK"))
        f.close(); s.close()
        s, f = self.session()
        self.assertTrue(self.send(f, "REGISTER minor1 17 South Minor DEMO-minor1").startswith("OK"))
        self.assertTrue(self.send(f, "VOTE C003").startswith("ERROR"))
        f.close(); s.close()
        self.assertTrue(self.send_new("AUTH nope 22 North DEMO-nope").startswith("ERROR"))

    def send_new(self, cmd):
        s, f = self.session()
        result = self.send(f, cmd)
        f.close(); s.close()
        return result

    def test_duplicate_and_region_restrictions(self):
        s, f = self.session()
        self.assertTrue(self.send(f, "REGISTER voter2 30 South Voter DEMO-voter2").startswith("OK"))
        self.assertTrue(self.send(f, "VOTE C001").startswith("ERROR"))
        self.assertTrue(self.send(f, "VOTE C003").startswith("OK"))
        self.assertTrue(self.send(f, "VOTE C004").startswith("ERROR"))
        f.close(); s.close()

    def test_concurrent_votes_and_consistency(self):
        def one_vote(i):
            s, f = self.session()
            try:
                a = self.send(f, f"REGISTER bulk{i} 20 North Bulk DEMO-bulk{i}")
                v = self.send(f, "VOTE C001")
                return a.startswith("OK") and v.startswith("OK")
            finally:
                f.close(); s.close()
        with ThreadPoolExecutor(max_workers=30) as pool:
            results = list(pool.map(one_vote, range(75)))
        self.assertTrue(all(results))
        stats = self.send_new("STATS")
        self.assertIn("TOTAL_VOTES_CAST=78", stats)

    def test_candidate_stats_and_turnout(self):
        stats = self.send_new("STATS")
        self.assertIn("TOTAL_CANDIDATES=6", stats)
        self.assertIn("TOTAL_REGISTERED_VOTERS=", stats)
        self.assertIn("TURNOUT_PERCENT=", stats)
        self.assertIn("CANDIDATE id=C001", stats)
        candidates = self.send_new("CANDIDATES")
        self.assertIn("TOTAL_CANDIDATES=6", candidates)

    def test_response_time_connectivity_and_recovery(self):
        started = time.monotonic()
        self.assertTrue(self.send_new("STATUS").startswith("RESULT"))
        self.assertLess(time.monotonic() - started, 1.0)
        # A dropped client connection must not stop the server from serving another client.
        s, _ = self.session(); s.close()
        self.assertTrue(self.send_new("STATUS").startswith("RESULT"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
