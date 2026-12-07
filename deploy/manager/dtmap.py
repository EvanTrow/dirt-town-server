#!/usr/bin/env python3
"""dtmap: the site map, a read-only web page that shows the hosted site in 3D.

The server shim (server/worldmap.cpp) writes what the game holds into <data_dir>/dtmap/:
  ground.bin      the ground's height, top material and water, when it changes
  objects.json    the trees and the rocks where they are now, when they change
  entities.json   machines, players, logs, every couple of seconds
This serves those files and the page, and turns the game's own models into small meshes
(dtassets.py) for the page to draw. It never changes anything, so its port can be published to
players. dtmanager.py runs it on a second port; it also runs by itself:

  python dtmap.py --game <server game folder> [--port 8090] [--bind 0.0.0.0]

  DT_MAP          0 turns the map off (in dtmanager)                       1
  DT_MAP_PORT     the map's port                                           8090
  DT_MAP_BIND     the address it listens on                                0.0.0.0

Python 3.11 or later, standard library only.
"""
from __future__ import annotations

import argparse
import gzip
import hashlib
import http.server
import json
import os
import re
import sys
import threading
import time
import tomllib
import urllib.parse

import dtassets

VERSION = "0.1.0"
HERE = os.path.dirname(os.path.abspath(__file__))
STATIC = os.path.join(HERE, "static", "map")

# The page's files: request path -> (file under static/map, content type). Nothing else is served
# from disk, so no request can name another file.
_JS = "text/javascript; charset=utf-8"
STATIC_FILES = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/map.js": ("map.js", _JS),
    "/map.css": ("map.css", "text/css; charset=utf-8"),
    "/vendor/three/three.module.js": ("vendor/three/three.module.js", _JS),
    "/vendor/three/three.core.js": ("vendor/three/three.core.js", _JS),
    "/vendor/three/OrbitControls.js": ("vendor/three/OrbitControls.js", _JS),
    "/vendor/three/ConvexGeometry.js": ("vendor/three/ConvexGeometry.js", _JS),
    "/vendor/three/ConvexHull.js": ("vendor/three/ConvexHull.js", _JS),
    "/vendor/three/CSS2DRenderer.js": ("vendor/three/CSS2DRenderer.js", _JS),
    "/vendor/three/LICENSE": ("vendor/three/LICENSE", "text/plain; charset=utf-8"),
}
MODEL_NAME = re.compile(r"^[a-z0-9_]+(?:/[a-z0-9_]+){0,2}$")
EXPORT_FILES = ("ground.bin", "objects.json", "entities.json")


def log(msg: str) -> None:
    print(f"[map] {msg}", flush=True)


class MapData:
    """Finds the shim's export and the game's models for one server game folder."""

    def __init__(self, game_dir: str, status=None):
        self.game = game_dir
        self.status = status  # () -> dict | None: the manager's last console status, if any
        self._lib = None
        self._lib_dir = None
        self._lock = threading.Lock()
        self._cache: dict = {}  # name -> (stamp, raw, gzipped, etag)
        self._cfg = None  # (stamp, dtserver.toml)

    def config(self) -> dict:
        """dtserver.toml, re-read only when it changes; {} if missing or unreadable."""
        path = os.path.join(self.game, "dtserver.toml")
        try:
            st = os.stat(path)
            stamp = (st.st_size, st.st_mtime_ns)
        except OSError:
            return {}
        hit = self._cfg
        if hit and hit[0] == stamp:
            return hit[1]
        try:
            with open(path, "rb") as f:
                cfg = tomllib.load(f)
        except (OSError, tomllib.TOMLDecodeError):
            cfg = hit[1] if hit else {}  # mid-write: keep the last good one
        self._cfg = (stamp, cfg)
        return cfg

    def enabled(self) -> bool:
        """[map] enabled in dtserver.toml (default on). Off, the page shows only that it is off."""
        v = self.config().get("map", {}).get("enabled", True)
        return v is not False

    def data_dir(self) -> str:
        """<game>/<data_dir>, as dtserver.toml's [server] data_dir sets it (default serverdata)."""
        d = self.config().get("server", {}).get("data_dir", "serverdata") or ""
        if not d:  # the game's own %APPDATA%: the shim then writes next to the exe
            return self.game
        d = d.replace("\\", "/")
        return d if os.path.isabs(d) else os.path.join(self.game, d)

    def export_dir(self) -> str:
        return os.path.join(self.data_dir(), "dtmap")

    def library(self) -> dtassets.Library:
        with self._lock:
            cache = os.path.join(self.export_dir(), "models")
            if self._lib is None or self._lib_dir != cache:
                self._lib = dtassets.Library(self.game, cache)
                self._lib_dir = cache
            return self._lib

    def file(self, name: str):
        """(raw, gzipped, etag) of one export file, re-read only when it changes; None if missing."""
        path = os.path.join(self.export_dir(), name)
        try:
            st = os.stat(path)
        except OSError:
            return None
        stamp = (st.st_size, st.st_mtime_ns)
        hit = self._cache.get(name)
        if hit and hit[0] == stamp:
            return hit[1:]
        try:
            with open(path, "rb") as f:
                raw = f.read()
        except OSError:
            return None
        etag = '"' + hashlib.sha1(raw).hexdigest()[:20] + '"'
        entry = (stamp, raw, gzip.compress(raw, 6), etag)
        self._cache[name] = entry
        return entry[1:]

    def age_s(self, name: str) -> float | None:
        try:
            return max(0.0, time.time() - os.stat(os.path.join(self.export_dir(), name)).st_mtime)
        except OSError:
            return None


class MapHandler(http.server.BaseHTTPRequestHandler):
    """GET and HEAD only. Every route is listed here; nothing reaches the manager's handlers."""
    server_version = f"dtmap/{VERSION}"
    protocol_version = "HTTP/1.1"
    data: MapData  # set on the subclass made by make_handler

    def log_message(self, fmt, *args):  # quiet: the page polls
        pass

    def _send(self, code: int, body: bytes, ctype: str, extra: dict | None = None, gz: bytes | None = None) -> None:
        use_gz = gz is not None and "gzip" in self.headers.get("Accept-Encoding", "")
        payload = gz if use_gz else body
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(payload)))
        if use_gz:
            self.send_header("Content-Encoding", "gzip")
        if gz is not None:
            self.send_header("Vary", "Accept-Encoding")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy",
                         "default-src 'self'; img-src 'self' data:; style-src 'self'; script-src 'self'; "
                         "connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'")
        extra = dict(extra or {})
        extra.setdefault("Cache-Control", "no-cache")
        for k, v in extra.items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(payload)

    def _json(self, obj, code: int = 200) -> None:
        body = json.dumps(obj, separators=(",", ":")).encode()
        self._send(code, body, "application/json", gz=gzip.compress(body, 5) if len(body) > 2048 else None)

    def _export(self, name: str, ctype: str) -> None:
        got = self.data.file(name)
        if got is None:
            return self._json({"error": "the server has not written the map yet"}, 404)
        raw, gz, etag = got
        if self.headers.get("If-None-Match") == etag:
            self.send_response(304)
            self.send_header("ETag", etag)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        self._send(200, raw, ctype, {"ETag": etag}, gz=gz)

    def _route(self):
        url = urllib.parse.urlsplit(self.path)
        path = url.path
        try:
            if self.command not in ("GET", "HEAD"):
                self.close_connection = True  # its body is never read
                return self._json({"error": "this page only reads"}, 405)
            if path in STATIC_FILES:
                name, ctype = STATIC_FILES[path]
                with open(os.path.join(STATIC, *name.split("/")), "rb") as f:
                    body = f.read()
                return self._send(200, body, ctype, gz=gzip.compress(body, 6) if len(body) > 4096 else None)
            if path.startswith("/fonts/"):
                return self.get_font(path[len("/fonts/"):])
            if path.startswith("/api/") and not self.data.enabled():
                # Turned off in the manager ([map] enabled = false): nothing about the site.
                return self._json({"off": True, "error": "the site map is turned off on this server"},
                                  200 if path == "/api/snapshot" else 404)
            if path == "/api/snapshot":
                return self.get_snapshot()
            if path == "/api/ground":
                return self._export("ground.bin", "application/octet-stream")
            if path == "/api/objects":
                return self._export("objects.json", "application/json")
            if path == "/api/models":
                return self.get_models()
            if path.startswith("/api/model/"):
                return self.get_model(path[len("/api/model/"):], urllib.parse.parse_qs(url.query))
            return self._json({"error": "not found"}, 404)
        except dtassets.PackError as e:
            return self._json({"error": f"the game's models: {e}"}, 503)
        except OSError as e:
            return self._json({"error": str(e)}, 500)

    do_GET = do_HEAD = _route
    do_POST = do_PUT = do_DELETE = do_PATCH = _route

    def get_font(self, name: str):
        data = dtassets.game_font(self.data.game, name)
        if data is None:
            return self._json({"error": "no such font"}, 404)
        self._send(200, data, "font/ttf", {"Cache-Control": "public, max-age=86400"}, gz=gzip.compress(data, 6))

    def get_snapshot(self):
        got = self.data.file("entities.json")
        snap = {}
        if got is not None:
            try:
                snap = json.loads(got[0])
            except ValueError:
                snap = {}
        snap["age_s"] = self.data.age_s("entities.json")
        status = self.data.status() if self.data.status else None
        if status is not None:
            snap["hosting"] = bool(status.get("hosting"))
            snap["server"] = status.get("name", "")
        self._json(snap)

    def get_models(self):
        index = self.data.library().index()
        models = {k: {"hash": v["hash"], "tris": v["tris"]} for k, v in index["models"].items()}
        self._json({"models": models, "ground": index.get("ground", {}), "trees": index.get("trees", {})})

    def get_model(self, name: str, q: dict):
        if not MODEL_NAME.match(name):
            return self._json({"error": "no such model"}, 404)
        lib = self.data.library()
        entry = lib.index()["models"].get(name)
        data = lib.model(name) if entry else None
        if data is None:
            return self._json({"error": "no such model"}, 404)
        # The page asks with ?h=<hash>: such a URL never changes, so browsers may keep it.
        cache = "public, max-age=31536000, immutable" if q.get("h", [""])[-1] == entry["hash"] else "no-cache"
        self._send(200, data, "application/octet-stream", {"Cache-Control": cache, "ETag": f'"{entry["hash"]}"'},
                   gz=gzip.compress(data, 6))


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def make_server(game_dir: str, bind: str, port: int, status=None) -> Server:
    data = MapData(game_dir, status)
    handler = type("BoundMapHandler", (MapHandler,), {"data": data})
    return Server((bind, port), handler)


def start(game_dir: str, status=None) -> Server | None:
    """For dtmanager: serve the map on DT_MAP_BIND:DT_MAP_PORT in a thread, unless DT_MAP=0."""
    if os.environ.get("DT_MAP", "1").strip().lower() in ("0", "false", "no", "off"):
        log("off (DT_MAP=0)")
        return None
    port = int(os.environ.get("DT_MAP_PORT", "8090"))
    bind = os.environ.get("DT_MAP_BIND", "0.0.0.0")
    try:
        httpd = make_server(game_dir, bind, port, status)
    except OSError as e:
        log(f"cannot listen on {bind}:{port}: {e}")
        return None
    threading.Thread(target=httpd.serve_forever, name="map-http", daemon=True).start()
    # Build the models now, not on the first visitor's request.
    threading.Thread(target=_warm, args=(httpd,), name="map-models", daemon=True).start()
    log(f"site map {VERSION} on http://{bind}:{port}/ (read-only)")
    return httpd


def _warm(httpd: Server) -> None:
    data = httpd.RequestHandlerClass.data
    try:
        t = time.time()
        n = len(data.library().index()["models"])
        log(f"{n} models from the game's data.pack ready in {time.time() - t:.1f} s")
    except (dtassets.PackError, OSError) as e:
        log(f"the game's models are not available: {e}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Serve the Dirt Town site map.")
    ap.add_argument("--game", default=os.environ.get("DTSERVER_DIR", "/opt/dtserver/game"),
                    help="the server's game folder (with dtserver.toml, data.pack and dirttown.exe)")
    ap.add_argument("--port", type=int, default=int(os.environ.get("DT_MAP_PORT", "8090")))
    ap.add_argument("--bind", default=os.environ.get("DT_MAP_BIND", "0.0.0.0"))
    a = ap.parse_args()
    httpd = make_server(a.game, a.bind, a.port)
    threading.Thread(target=_warm, args=(httpd,), daemon=True).start()
    log(f"site map {VERSION} on http://{a.bind}:{a.port}/ for {a.game}")
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
