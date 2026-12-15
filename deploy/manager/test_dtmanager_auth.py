"""Unit tests for dtmanager.py optional HTTP Basic Auth and IPv4 CIDR ban validation."""
import base64
import os
import threading
import unittest
import urllib.error
import urllib.request

import dtmanager


class TestBanValidation(unittest.TestCase):
    def test_valid_entries(self):
        self.assertTrue(dtmanager.valid_ban_entry("76561198000000001"))
        self.assertTrue(dtmanager.valid_ban_entry("203.0.113.10"))
        self.assertTrue(dtmanager.valid_ban_entry("203.0.113.0/24"))
        self.assertTrue(dtmanager.valid_ban_entry("10.0.0.1/32"))
        self.assertTrue(dtmanager.valid_ban_entry("0.0.0.0/0"))

    def test_invalid_entries(self):
        self.assertFalse(dtmanager.valid_ban_entry(""))
        self.assertFalse(dtmanager.valid_ban_entry("12345"))
        self.assertFalse(dtmanager.valid_ban_entry("203.0.113.300"))
        self.assertFalse(dtmanager.valid_ban_entry("203.0.113.0/33"))
        self.assertFalse(dtmanager.valid_ban_entry("not-an-ip"))
        self.assertFalse(dtmanager.valid_ban_entry("203.0.113.10:27015"))


class TestBasicAuth(unittest.TestCase):
    def setUp(self):
        self._orig_user = os.environ.get("DT_WEB_USER")
        self._orig_pass = os.environ.get("DT_WEB_PASS")

    def tearDown(self):
        for k, v in (("DT_WEB_USER", self._orig_user), ("DT_WEB_PASS", self._orig_pass)):
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v

    def test_check_basic_auth_helper(self):
        tok = "Basic " + base64.b64encode(b"admin:s3cr3t").decode("ascii")
        bad = "Basic " + base64.b64encode(b"admin:wrong").decode("ascii")
        bad_user = "Basic " + base64.b64encode(b"other:s3cr3t").decode("ascii")
        self.assertTrue(dtmanager.check_basic_auth(None, "", ""))
        self.assertTrue(dtmanager.check_basic_auth(tok, "admin", "s3cr3t"))
        self.assertFalse(dtmanager.check_basic_auth(None, "admin", "s3cr3t"))
        self.assertFalse(dtmanager.check_basic_auth("Bearer abc", "admin", "s3cr3t"))
        self.assertFalse(dtmanager.check_basic_auth("Basic !!!not-base64!!!", "admin", "s3cr3t"))
        self.assertFalse(dtmanager.check_basic_auth(bad, "admin", "s3cr3t"))
        self.assertFalse(dtmanager.check_basic_auth(bad_user, "admin", "s3cr3t"))

    def test_http_handler_enforces_basic_auth(self):
        os.environ["DT_WEB_USER"] = "ops"
        os.environ["DT_WEB_PASS"] = "hunter2:with:colons"
        httpd = dtmanager.Server(("127.0.0.1", 0), dtmanager.Handler)
        port = httpd.server_address[1]
        t = threading.Thread(target=httpd.serve_forever, daemon=True)
        t.start()
        try:
            url = f"http://127.0.0.1:{port}/style.css"
            # Missing Authorization header -> 401 with WWW-Authenticate
            with self.assertRaises(urllib.error.HTTPError) as ctx:
                urllib.request.urlopen(url, timeout=5)
            self.assertEqual(ctx.exception.code, 401)
            self.assertIn("Basic", ctx.exception.headers.get("WWW-Authenticate", ""))

            # Wrong credentials -> 401
            bad_req = urllib.request.Request(
                url,
                headers={"Authorization": "Basic " + base64.b64encode(b"ops:wrong").decode("ascii")},
            )
            with self.assertRaises(urllib.error.HTTPError) as ctx:
                urllib.request.urlopen(bad_req, timeout=5)
            self.assertEqual(ctx.exception.code, 401)

            # Valid credentials (including colons in password) -> 200
            ok_req = urllib.request.Request(
                url,
                headers={"Authorization": "Basic " + base64.b64encode(b"ops:hunter2:with:colons").decode("ascii")},
            )
            with urllib.request.urlopen(ok_req, timeout=5) as resp:
                self.assertEqual(resp.status, 200)
        finally:
            httpd.shutdown()
            httpd.server_close()


if __name__ == "__main__":
    unittest.main()
