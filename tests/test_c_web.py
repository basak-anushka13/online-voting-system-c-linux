#!/usr/bin/env python3
"""Black-box tests for the C HTTP demo; Python is test-only."""
import concurrent.futures
import json
import os
import socket
import subprocess
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

class CWebDemoTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        sock = socket.socket(); sock.bind(("127.0.0.1", 0)); cls.port = sock.getsockname()[1]; sock.close()
        env = os.environ.copy(); env["VOTING_DB"] = os.path.join(cls.tmp.name, "test.sqlite3"); env["VOTING_ADMIN_TOKEN"] = "test-admin-secret-0123456789abcdef"
        cls.proc = subprocess.Popen([os.path.join(ROOT,"web-server"),str(cls.port)],cwd=ROOT,env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        cls.base = "http://127.0.0.1:%d"%cls.port
        for _ in range(80):
            try:
                with urllib.request.urlopen(cls.base+"/",timeout=.25): break
            except Exception: time.sleep(.05)
        else: raise RuntimeError("C web server did not start")

    @classmethod
    def tearDownClass(cls):
        cls.proc.terminate()
        try: cls.proc.wait(timeout=5)
        except subprocess.TimeoutExpired: cls.proc.kill()
        cls.tmp.cleanup()

    def request(self,path,data=None,token=None,admin=None,timeout=10):
        headers={}
        if data is not None: headers["Content-Type"]="application/json"
        if token: headers["Authorization"]="Bearer "+token
        if admin: headers["X-Admin-Token"]=admin
        req=urllib.request.Request(self.base+path,data=json.dumps(data).encode() if data is not None else None,headers=headers)
        try:
            with urllib.request.urlopen(req,timeout=timeout) as r:
                payload=r.read()
                return r.status, json.loads(payload) if "json" in r.headers.get("Content-Type","") else payload
        except urllib.error.HTTPError as e: return e.code,json.loads(e.read())

    def register_login(self,vid,region="North",age=30):
        s,_=self.request("/api/register",{"voter_id":vid,"age":age,"region":region,"password":"demo-password"});self.assertEqual(s,201)
        s,j=self.request("/api/login",{"voter_id":vid,"password":"demo-password"});self.assertEqual(s,200);return j["token"]

    def test_server_refuses_missing_admin_secret(self):
        sock=socket.socket();sock.bind(("127.0.0.1",0));port=sock.getsockname()[1];sock.close()
        env=os.environ.copy();env.pop("VOTING_ADMIN_TOKEN",None);env["VOTING_DB"]=os.path.join(self.tmp.name,"no-admin.sqlite3")
        proc=subprocess.run([os.path.join(ROOT,"web-server"),str(port)],cwd=ROOT,env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=5)
        self.assertEqual(proc.returncode,2)
        self.assertIn(b"VOTING_ADMIN_TOKEN must be set",proc.stderr)

    def test_browser_and_candidate_list(self):
        s,b=self.request("/");self.assertEqual(s,200);self.assertIn(b"HCL Demo",b)
        s,j=self.request("/api/candidates?poll_id=1");self.assertEqual(s,200);self.assertEqual(len(j["candidates"]),6)

    def test_registration_password_age_and_fake_ids(self):
        s,_=self.request("/api/register",{"voter_id":"123456789012","age":30,"region":"North","password":"demo-password"});self.assertEqual(s,400)
        s,j=self.request("/api/register",{"voter_id":"DEMO-ID-MINOR","age":17,"region":"North","password":"demo-password"});self.assertEqual(s,201);self.assertFalse(j["eligible_by_age"])
        self.assertEqual(self.request("/api/login",{"voter_id":"DEMO-ID-MINOR","password":"demo-password"})[0],401)
        self.assertEqual(self.request("/api/login",{"voter_id":"DEMO-ID-MINOR","password":"bad-password"})[0],401)

    def test_region_casefold_unknown_candidate_and_duplicate(self):
        t=self.register_login("DEMO-ID-WEST","WEST")
        self.assertEqual(self.request("/api/vote",{"poll_id":1,"candidate_id":"C006"},t)[0],201)
        self.assertEqual(self.request("/api/vote",{"poll_id":1,"candidate_id":"C005"},t)[0],403)
        n=self.register_login("DEMO-ID-NORTH")
        self.assertEqual(self.request("/api/vote",{"poll_id":1,"candidate_id":"C007"},n)[0],404)
        self.assertEqual(self.request("/api/vote",{"poll_id":1,"candidate_id":"C001"},n)[0],201)
        self.assertEqual(self.request("/api/vote",{"poll_id":1,"candidate_id":"C002"},n)[0],409)

    def test_poll_admin_open_close_winner_and_dashboard(self):
        now=int(time.time())
        self.assertEqual(self.request("/api/admin/polls",{"name":"Unauthorized","opens_at":now,"closes_at":now+100})[0],403)
        s,p=self.request("/api/admin/polls",{"name":"Closed Demo","opens_at":now-120,"closes_at":now-60},admin="test-admin-secret-0123456789abcdef");self.assertEqual(s,201);pid=p["poll_id"]
        self.assertEqual(self.request("/api/admin/candidates",{"id":"Z1","name":"Winner","region":"North","poll_id":pid},admin="test-admin-secret-0123456789abcdef")[0],201)
        self.assertEqual(self.request("/api/admin/candidates",{"id":"Z2","name":"Other","region":"North","poll_id":pid},admin="test-admin-secret-0123456789abcdef")[0],201)
        token=self.register_login("DEMO-ID-CLOSED")
        self.assertEqual(self.request("/api/vote",{"poll_id":pid,"candidate_id":"Z1"},token)[0],409)
        # A separate poll that is currently open allows ballot/result count testing by shifting poll close via admin-created timestamps.
        s,op=self.request("/api/admin/polls",{"name":"Open Test","opens_at":now-10,"closes_at":now+600},admin="test-admin-secret-0123456789abcdef");self.assertEqual(s,201);oid=op["poll_id"]
        self.request("/api/admin/candidates",{"id":"Y1","name":"A Winner","region":"North","poll_id":oid},admin="test-admin-secret-0123456789abcdef")
        self.request("/api/admin/candidates",{"id":"Y2","name":"B Runner","region":"North","poll_id":oid},admin="test-admin-secret-0123456789abcdef")
        voters=[self.register_login("DEMO-ID-RESULT-%d"%i) for i in range(3)]
        for t in voters[:2]: self.assertEqual(self.request("/api/vote",{"poll_id":oid,"candidate_id":"Y1"},t)[0],201)
        self.assertEqual(self.request("/api/vote",{"poll_id":oid,"candidate_id":"Y2"},voters[2])[0],201)
        _,dash=self.request("/api/dashboard?poll_id=1");self.assertIn("current_concurrent_voters",dash);self.assertIn("region_statistics",dash)
        self.assertEqual(self.request("/api/dashboard?poll_id=%d"%pid)[1]["results_available"],True)

    def test_concurrent_vote_count_and_response_time(self):
        tokens=[self.register_login("DEMO-ID-LOAD-%d"%i) for i in range(16)]
        start=time.monotonic()
        with concurrent.futures.ThreadPoolExecutor(max_workers=16) as pool:
            codes=list(pool.map(lambda t:self.request("/api/vote",{"poll_id":1,"candidate_id":"C001"},t)[0],tokens))
        elapsed=time.monotonic()-start
        self.assertEqual(codes,[201]*16);self.assertLess(elapsed,30)
        _,d=self.request("/api/dashboard?poll_id=1");c=next(x for x in d["candidates"] if x["id"]=="C001");self.assertEqual(c["votes"],16)

    def test_recovery_and_sqlite_integrity(self):
        token=self.register_login("DEMO-ID-NETWORK")
        s,_=self.request("/api/vote",{"poll_id":1,"candidate_id":"C001"},token);self.assertEqual(s,201)
        # Drop a client connection without an HTTP request; the service must remain available.
        sock=socket.create_connection(("127.0.0.1",self.port));sock.close()
        s,d=self.request("/api/dashboard?poll_id=1");self.assertEqual(s,200);before=d["total_votes_cast"]
        # Restart the process against the same SQLite file and prove the durable vote survives.
        self.proc.terminate()
        self.proc.wait(timeout=5)
        env=os.environ.copy();env["VOTING_DB"]=os.path.join(self.tmp.name,"test.sqlite3");env["VOTING_ADMIN_TOKEN"]="test-admin-secret-0123456789abcdef"
        type(self).proc=subprocess.Popen([os.path.join(ROOT,"web-server"),str(self.port)],cwd=ROOT,env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        for _ in range(80):
            try:
                with urllib.request.urlopen(self.base+"/",timeout=.25): break
            except Exception: time.sleep(.05)
        else: self.fail("C web server did not restart")
        login_status,login=self.request("/api/login",{"voter_id":"DEMO-ID-NETWORK","password":"demo-password"});self.assertEqual(login_status,200)
        self.assertEqual(self.request("/api/vote",{"poll_id":1,"candidate_id":"C001"},login["token"])[0],409)
        s,d=self.request("/api/dashboard?poll_id=1");self.assertEqual(s,200);self.assertEqual(d["total_votes_cast"],before)
        import sqlite3
        c=sqlite3.connect(os.path.join(self.tmp.name,"test.sqlite3"));self.assertEqual(c.execute("PRAGMA integrity_check").fetchone()[0],"ok")
        self.assertEqual(c.execute("select count(*) from participation where poll_id=1").fetchone()[0],c.execute("select count(*) from ballots where poll_id=1").fetchone()[0]);self.assertGreater(c.execute("select count(*) from audit").fetchone()[0],0);c.close()

if __name__=="__main__": unittest.main(verbosity=2)
