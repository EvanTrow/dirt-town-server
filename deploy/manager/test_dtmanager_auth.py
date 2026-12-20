"""Unit tests for dtmanager.py optional HTTP Basic Auth and IPv4 CIDR ban validation."""
import base64
import http.client
import os
import threading
import unittest

import dtmanager


class DtManagerSecurityTests(unittest.TestCase):
    def setUp(self):
        self._old_user = os.environ.pop("DT_WEB_USER", None)
        self._old_pass = os.environ.pop("DT_WEB_PASS", None)

    def tearDown(self):
        os.environ.pop("DT_WEB_USER", None)
        os.environ.pop("DT_WEB_PASS", None)
        if self._old_user is not None:
            os.environ["DT_WEB_USER"] = self._old_user
        if self._old_pass is not None:
            os.environ["DT_WEB_PASS"] = self._old_pass

    def test_valid_ban_entry(self):
        # SteamID64
        self.assertTrue(dtmanager.valid_ban_entry("76561198000000001"))
        self.assertFalse(dtmanager.valid_ban_entry("12345"))
        # Single IPv4
        self.assertTrue(dtmanager.valid_ban_entry("203.0.113.42"))
        # IPv4 CIDR
        self.assertTrue(dtmanager.valid_ban_entry("203.0.113.0/24"))
        self.assertTrue(dtmanager.valid_ban_entry("10.0.0.1/32"))
        self.assertTrue(dtmanager.valid_ban_entry("192.168.1.55/24"))
        # Invalid
        self.assertFalse(dtmanager.valid_ban_entry("203.0.113.0/33"))
        self.assertFalse(dtmanager.valid_ban_entry("203.0.113.0/24junk"))
        self.assertFalse(dtmanager.valid_ban_entry("not-an-ip"))
        self.assertFalse(dtmanager.valid_ban_entry(""))

    def test_check_basic_auth_ascii_and_utf8(self):
        tok = "Basic " + base64.b64encode(b"admin:s3cr3t").decode("ascii")
        bad = "Basic " + base64.b64encode(b"admin:wrong").decode("ascii")
        bad_user = "Basic " + base64.b64encode(b"other:s3cr3t").decode("ascii")
        utf8_ok = "Basic " + base64.b64encode("admin:pä$$wört:€".encode("utf-8")).decode("ascii")
        utf8_bad = "Basic " + base64.b64encode("admin:fälsch".encode("utf-8")).decode("ascii")

        self.assertTrue(dtmanager.check_basic_auth(None, "", ""))
        self.assertTrue(dtmanager.check_basic_auth(tok, "admin", "s3cr3t"))
        self.assertTrue(dtmanager.check_basic_auth(utf8_ok, "admin", "pä$$wört:€"))
        self.assertFalse(dtmanager.check_basic_auth(utf8_bad, "admin", "pä$$wört:€"))
        self.assertFalse(dtmanager.check_basic_auth(utf8_bad, "admin", "ascii-only"))
        self.assertFalse(dtmanager.check_basic_auth(None, "admin", "s3cr3t"))
        self.assertFalse(dtmanager.check_basic_auth("Bearer abc", "admin", "s3cr3t"))
        self.assertFalse(dtmanager.check_basic_auth("Basic !!!not-base64!!!", "admin", "s3cr3t"))
        self.assertFalse(dtmanager.check_basic_auth(bad, "admin", "s3cr3t"))
        self.assertFalse(dtmanager.check_basic_auth(bad_user, "admin", "s3cr3t"))

    def test_http_handler_enforces_basic_auth(self):
        os.environ["DT_WEB_USER"] = "ops"
        os.environ["DT_WEB_PASS"] = "hunter2:äöü:colons"
        httpd = dtmanager.Server(("127.0.0.1", 0), dtmanager.Handler)
        port = httpd.server_address[1]
        t = threading.Thread(target=httpd.serve_forever, daemon=True)
        t.start()
        try:
            def fetch(headers=None):
                conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    conn.request("GET", "/style.css", headers=headers or {})
                    resp = conn.getresponse()
                    body = resp.read()
                    return resp.status, dict(resp.getheaders()), body
                finally:
                    conn.close()

            # Missing Authorization header -> 401 with WWW-Authenticate
            code, hdrs, _ = fetch()
            self.assertEqual(code, 401)
            self.assertIn("Basic", hdrs.get("WWW-Authenticate", ""))

            # Wrong credentials (including UTF-8) -> 401
            code, _, _ = fetch(
                {"Authorization": "Basic " + base64.b64encode("ops:fälsch".encode("utf-8")).decode("ascii")}
            )
            self.assertEqual(code, 401)

            # Valid UTF-8 credentials with colons -> 200
            code, _, _ = fetch(
                {"Authorization": "Basic " + base64.b64encode("ops:hunter2:äöü:colons".encode("utf-8")).decode("ascii")}
            )
            self.assertEqual(code, 200)
        finally:
            httpd.shutdown()
            httpd.server_close()


if __name__ == "__main__":
    unittest.main()
