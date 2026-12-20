"""Tests of who may do what in dtmanager.py: no login, DT_WEB_PASS, user accounts and the login limit."""
import base64
import http.client
import json
import os
import tempfile
import threading
import unittest
from unittest import mock

import dtmanager as m

ADMIN, MOD = ("boss", "admin-password"), ("helper", "mod-password")
HANDLERS = [n for n in dir(m.Handler) if n.startswith(("get_api_", "post_api_"))]
REAL = {"get_api_auth_me", "post_api_auth_login", "post_api_auth_logout", "get_api_users", "post_api_users"}
PATHS = {"post_api_game_settings": "/api/game-settings"}


def path_of(handler: str) -> str:
    return PATHS.get(handler) or "/" + handler.split("_", 1)[1].replace("_", "/")


class Stubbed(m.Handler):
    """The real routing and login, with every call that needs a game server answering just "reached"."""


for _name in HANDLERS:
    if _name not in REAL:
        setattr(Stubbed, _name, lambda self, q, n=_name: self._json({"reached": n}))


def basic(user: str, password: str) -> dict:
    return {"Authorization": "Basic " + base64.b64encode(f"{user}:{password}".encode()).decode()}


class AuthCase(unittest.TestCase):
    env: dict = {}

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.file = os.path.join(self.dir.name, "dtusers.json")
        clean = {"DT_WEB_USER": "", "DT_WEB_PASS": "", "DT_WEB_TRUSTED_PROXIES": ""}
        for p in (mock.patch.dict(os.environ, {**clean, "DT_USERS_FILE": self.file, **self.env}),
                  mock.patch.object(m, "log"), mock.patch.object(m.time, "sleep")):
            p.start()
            self.addCleanup(p.stop)
        for d in (m.SESSIONS, m.LOGIN_FAILS, m.GOOD_LOGINS):
            d.clear()
        self.httpd = m.Server(("127.0.0.1", 0), Stubbed)
        threading.Thread(target=self.httpd.serve_forever, args=(0.01,), daemon=True).start()
        self.addCleanup(self.httpd.server_close)
        self.addCleanup(self.httpd.shutdown)

    def call(self, method, path, body=None, headers=None, cookie=None):
        c = http.client.HTTPConnection("127.0.0.1", self.httpd.server_address[1], timeout=10)
        h = {"X-DT": "1", "Content-Type": "application/json", **(headers or {})}
        if cookie:
            h["Cookie"] = cookie
        try:
            c.request(method, path, json.dumps(body or {}) if method == "POST" else None, h)
            r = c.getresponse()
            data = r.read()
            try:
                data = json.loads(data)
            except ValueError:
                pass
            return r.status, data, dict(r.getheaders())
        finally:
            c.close()

    def add_users(self):
        m.save_users({ADMIN[0]: {"hash": m.hash_password(ADMIN[1]), "role": "admin"},
                      MOD[0]: {"hash": m.hash_password(MOD[1]), "role": "mod"}})

    def login(self, user, password, headers=None):
        code, data, h = self.call("POST", "/api/auth/login", {"username": user, "password": password}, headers)
        return code, (h.get("Set-Cookie") or "").split(";")[0]


class NoLogin(AuthCase):
    def test_page_works_as_before_there_were_logins(self):
        for n in HANDLERS:
            if n not in REAL:
                self.assertEqual(self.call(n.split("_")[0].upper(), path_of(n))[:2], (200, {"reached": n}))
        # A proxy that asks for a password passes its own login on: it means nothing here.
        self.assertEqual(self.call("GET", "/api/state", headers=basic("proxy", "x"))[0], 200)
        self.assertEqual(self.call("GET", "/api/auth/me")[1],
                         {"auth_required": False, "has_users": False, "user": None, "role": "admin"})

    def test_first_user_is_admin_and_shuts_the_page(self):
        self.assertEqual(self.call("POST", "/api/users", {"action": "add", "username": "a1", "password": "12345678", "role": "mod"})[0], 200)
        self.assertEqual(self.call("GET", "/api/state")[0], 401)
        code, cookie = self.login("a1", "12345678")
        self.assertEqual(code, 200)
        self.assertEqual(self.call("GET", "/api/settings", cookie=cookie)[0], 200)

    def test_broken_accounts_file_does_not_open_the_page(self):
        for text in ("", "{", "[]", "{}", '{"a": {}}'):
            with open(self.file, "w") as f:
                f.write(text)
            self.assertEqual(self.call("GET", "/api/state")[0], 503, text)
            self.assertEqual(self.call("POST", "/api/users", {"action": "add", "username": "a1", "password": "12345678"})[0], 503)


class Accounts(AuthCase):
    def setUp(self):
        super().setUp()
        self.add_users()

    def test_what_each_role_reaches(self):
        _, admin = self.login(*ADMIN)
        _, mod = self.login(*MOD)
        for n in HANDLERS:
            if n in m.OPEN_HANDLERS:
                continue
            method, path = n.split("_")[0].upper(), path_of(n)
            may = n in m.MOD_HANDLERS
            for p in (path, path + "/", path.replace("-", "_"), path.replace("-", "/"), path + "//", "/" + path,
                      path.replace("/api/", "/api//"), path.upper(), path.replace("/", "_").replace("_", "/", 1), path + "%2f"):
                with self.subTest(path=p, method=method):
                    self.assertEqual(self.call(method, p)[0], 401)
                    code, data, _ = self.call(method, p, cookie=mod)
                    if p == path:
                        self.assertEqual(code, 200 if may else 403)
                    elif not may:
                        self.assertIn(code, (403, 404))
                        self.assertNotIn("reached", data)
            self.assertIn(self.call(method, path, cookie=admin)[0], (200, 400) if n == "post_api_users" else (200,))

    def test_sign_in_page_is_reachable(self):
        for p in ("/", "/app.js", "/style.css", "/api/auth/me"):
            self.assertEqual(self.call("GET", p)[0], 200)

    def test_signing_out_leaves_the_connection_usable(self):
        _, admin = self.login(*ADMIN)
        c = http.client.HTTPConnection("127.0.0.1", self.httpd.server_address[1], timeout=10)
        self.addCleanup(c.close)
        c.request("POST", "/api/auth/logout", "{}", {"X-DT": "1", "Cookie": admin})
        r = c.getresponse()
        self.assertEqual((r.status, json.loads(r.read())), (200, {"ok": True}))
        c.request("GET", "/api/auth/me", headers={"Cookie": admin})  # on the same connection, as a browser does
        r = c.getresponse()
        self.assertEqual((r.status, json.loads(r.read())["user"]), (200, None))

    def test_new_password_signs_the_others_out(self):
        _, admin = self.login(*ADMIN)
        _, mod = self.login(*MOD)
        self.call("POST", "/api/users", {"action": "passwd", "username": MOD[0], "password": "another-one"}, cookie=admin)
        self.assertEqual(self.call("GET", "/api/state", cookie=mod)[0], 401)
        self.assertEqual(self.call("GET", "/api/state", headers=basic(*MOD))[0], 401)
        self.assertEqual(self.call("GET", "/api/state", headers=basic(MOD[0], "another-one"))[0], 200)
        self.call("POST", "/api/users", {"action": "passwd", "username": ADMIN[0], "password": "my-new-one"}, cookie=admin)
        self.assertEqual(self.call("GET", "/api/state", cookie=admin)[0], 200)

    def test_basic_auth_counts_towards_the_limit(self):
        for i in range(m.RATE_MAX_FAILS):
            self.assertEqual(self.call("GET", "/api/state", headers=basic(ADMIN[0], f"guess{i}"))[0], 401)
        code, data, h = self.call("GET", "/api/state", headers=basic(*ADMIN))
        self.assertEqual((code, h["Retry-After"]), (429, str(data["retry_after"])))
        self.assertEqual(self.login(*ADMIN)[0], 429)

    def test_signed_in_users_stay_in_during_a_lockout(self):
        _, admin = self.login(*ADMIN)
        for i in range(m.RATE_MAX_FAILS):
            self.login(ADMIN[0], f"guess{i}")
        self.assertEqual(self.login(*ADMIN)[0], 429)
        self.assertEqual(self.call("GET", "/api/state", cookie=admin)[0], 200)

    def test_signing_in_does_not_buy_more_guesses(self):
        codes = []
        for i in range(m.RATE_MAX_FAILS + 1):
            codes.append(self.login(ADMIN[0], f"guess{i}")[0])
            self.login(*MOD)
        self.assertEqual(codes, [401] * m.RATE_MAX_FAILS + [429])

    def test_signing_in_clears_ones_own_typos(self):
        for _ in range(3):
            for i in range(m.RATE_MAX_FAILS - 1):
                self.assertEqual(self.login(ADMIN[0], f"typo{i}")[0], 401)
            self.assertEqual(self.login(*ADMIN)[0], 200)

    def test_an_open_page_does_not_buy_more_guesses(self):
        codes = []
        for i in range(m.RATE_MAX_FAILS + 1):
            self.call("GET", "/api/state", headers=basic(*ADMIN))  # a signed-in browser at the same address
            codes.append(self.login(ADMIN[0], f"guess{i}")[0])
        self.assertEqual(codes, [401] * m.RATE_MAX_FAILS + [429])

    def test_guesses_sent_at_once_are_all_counted(self):
        codes = []
        ts = [threading.Thread(target=lambda i=i: codes.append(self.call("GET", "/api/state", headers=basic(ADMIN[0], f"g{i}"))[0]))
              for i in range(20)]
        [t.start() for t in ts]
        [t.join() for t in ts]
        self.assertEqual(sorted(codes), [401] * m.RATE_MAX_FAILS + [429] * (20 - m.RATE_MAX_FAILS))

    def test_a_proxys_own_login_does_not_lock_out(self):
        for _ in range(20):
            self.assertEqual(self.call("GET", "/api/state", headers=basic("proxy", "its-password"))[0], 401)
        self.assertEqual(self.login(*ADMIN, headers=basic("proxy", "its-password"))[0], 200)

    def test_basic_auth_is_hashed_once(self):
        with mock.patch.object(m, "verify_password", side_effect=m.verify_password) as v:
            for _ in range(5):
                self.assertEqual(self.call("GET", "/api/state", headers=basic(*MOD))[0], 200)
                self.assertEqual(self.call("GET", "/api/state", headers=basic(MOD[0], "wrong"))[0], 401)
        self.assertEqual(v.call_count, 2)

    def test_made_up_forwarded_address_does_not_dodge_the_limit(self):
        # The tests call from 127.0.0.1, so as through a proxy there, which adds the last address.
        for i in range(m.RATE_MAX_FAILS):
            self.login(ADMIN[0], f"guess{i}", {"X-Forwarded-For": f"10.9.9.{i}, 198.51.100.7"})
        self.assertEqual(self.login(*ADMIN, headers={"X-Forwarded-For": "10.1.1.1, 198.51.100.7"})[0], 429)
        self.assertEqual(self.login(*ADMIN, headers={"X-Forwarded-For": "198.51.100.8"})[0], 200)


class OnePassword(AuthCase):
    env = {"DT_WEB_USER": "ops", "DT_WEB_PASS": "hunter2:äöü:colons"}

    def test_the_browser_is_asked(self):
        code, _, h = self.call("GET", "/")
        self.assertEqual(code, 401)
        self.assertIn("Basic", h["WWW-Authenticate"])
        self.assertEqual(self.call("GET", "/", headers=basic("ops", "fälsch"))[0], 401)
        for bad in ("Bearer abc", "Basic !!!", "Basic " + base64.b64encode(b"\xff\xfe").decode(), "Basic " + base64.b64encode(b"ops").decode()):
            self.assertEqual(self.call("GET", "/", headers={"Authorization": bad})[0], 401)
        self.assertEqual(self.call("GET", "/", headers=basic("ops", self.env["DT_WEB_PASS"]))[0], 200)
        self.assertEqual(self.call("POST", "/api/settings", headers=basic("ops", self.env["DT_WEB_PASS"]))[0], 200)

    def test_limit(self):
        for i in range(m.RATE_MAX_FAILS):
            self.call("GET", "/", headers=basic("ops", f"guess{i}"))
        self.assertEqual(self.call("GET", "/", headers=basic("ops", self.env["DT_WEB_PASS"]))[0], 429)


class Pieces(unittest.TestCase):
    def test_client_ip(self):
        with mock.patch.dict(os.environ, {"DT_WEB_TRUSTED_PROXIES": "172.18.0.2, 10.0.0.0/24, junk"}):
            for peer, sent, want in (
                ("203.0.113.5", ["127.0.0.1"], "203.0.113.5"),  # not a proxy: what it says is ignored
                ("127.0.0.1", [], "127.0.0.1"),
                ("127.0.0.1", ["127.0.0.1, 203.0.113.5"], "203.0.113.5"),
                ("::1", ["1.2.3.4", "203.0.113.5"], "203.0.113.5"),
                ("172.18.0.2", ["6.6.6.6, 203.0.113.5, 10.0.0.9"], "203.0.113.5"),
                ("172.18.0.3", ["203.0.113.5"], "172.18.0.3"),
                ("127.0.0.1", ["1.2.3.4, junk"], "127.0.0.1"),
                ("127.0.0.1", ["2001:db8::1"], "2001:db8::1"),
            ):
                self.assertEqual(m.client_ip(peer, sent), want, (peer, sent))

    def test_valid_ban_entry(self):
        for e in ("76561198000000001", "203.0.113.42", "203.0.113.0/24", "10.0.0.1/32", "192.168.1.55/24"):
            self.assertTrue(m.valid_ban_entry(e), e)
        for e in ("12345", "203.0.113.0/33", "203.0.113.0/24junk", "not-an-ip", ""):
            self.assertFalse(m.valid_ban_entry(e), e)


if __name__ == "__main__":
    unittest.main()
