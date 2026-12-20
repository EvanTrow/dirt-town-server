#!/usr/bin/env python3
"""dtmanager: runs the Dirt Town dedicated server and serves a web page to manage it.

It starts the server (run.sh), restarts it if it dies, stops it cleanly through the shim's
console, and serves a page on DT_WEB_PORT to watch it, pick the site it hosts, edit every
dtserver.toml setting and the game's own settings, and handle saves, players and bans.
Python 3.11 or later, standard library only.

  DTSERVER_DIR      the server's game folder                                /opt/dtserver/game
  DT_RUN            the script that runs the game                           /opt/dtserver/run.sh
  DT_WEB_PORT       the page's port                                         8080
  DT_WEB_BIND       the address it listens on                               0.0.0.0
  DT_AUTOSTART      1 = start the server when the manager starts            1
  DT_AUTO_RESTART   1 = start it again when it exits by itself              1
  DT_STOP_SECONDS   warning time when the manager itself is stopped         10
  DT_STOP_REASON    shown to players then                                   "the server is restarting"
  DT_FROZEN_S       a console silent this long, with no CPU use, means the
                    game froze: it is ended and started again               120
  DT_MAP            0 = no site map                                         1
  DT_MAP_PORT       the site map's port: read-only, safe to publish         8090
  DT_MAP_BIND       the address it listens on                               0.0.0.0

The page has no password and no TLS: anyone who reaches the port controls the server. Put it
behind a reverse proxy that adds both (nginx with auth_basic, say), and publish the port only to
that proxy. The site map (dtmap.py) is different: it only shows the site, so its port can go
to players.
"""
from __future__ import annotations

import base64
import collections
import datetime as dt
import getpass
import hashlib
import hmac
from http import cookies as http_cookies
import http.server
import ipaddress
import json
import os
import re
import secrets
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import tomllib
import urllib.parse
import zipfile

import dtassets
import dtmap

VERSION = "0.1.0"
GAME = os.environ.get("DTSERVER_DIR", "/opt/dtserver/game")
RUN = os.environ.get("DT_RUN", "/opt/dtserver/run.sh")
HERE = os.path.dirname(os.path.abspath(__file__))
STATIC = os.path.join(HERE, "static")
CONFIG = os.path.join(GAME, "dtserver.toml")


def env_flag(name: str, default: bool) -> bool:
    v = os.environ.get(name)
    return default if v is None or v == "" else v.strip().lower() in ("1", "true", "yes", "on")


def log(msg: str) -> None:
    print(f"[manager] {msg}", flush=True)


# ---- dtserver.toml: what each key is ----------------------------------------------------------
# kind: str, secret, int, bool, list. live: the console command that applies it at once.
def K(section, key, kind, default, label, help="", live=None, lo=None, hi=None):
    return {"section": section, "key": key, "id": f"{section}.{key}", "kind": kind, "default": default,
            "label": label, "help": help, "live": live, "min": lo, "max": hi}


SCHEMA = [
    K("server", "name", "str", "Dirt Town dedicated server", "Server name", "Shown in the server browser."),
    K("server", "public_ip", "str", "", "Public IPv4 address",
      "The address players reach (the LAN address for a LAN-only server). It goes into the server ID "
      "players join with, so changing it changes that ID, and the folder the game keeps its saves in."),
    K("server", "bind_ip", "str", "0.0.0.0", "Bind address", "The local address the game port listens on."),
    K("server", "game_port", "int", 27015, "Game port (UDP)",
      "Part of the server ID. In Docker the published port must be the same number.", lo=1, hi=65535),
    K("server", "info_port", "int", 27016, "Info port (UDP)", "Server-browser queries; 0 turns them off.", lo=0, hi=65535),
    K("server", "control_port", "int", 27017, "Console port (TCP, 127.0.0.1 only)",
      "This page talks to the server through it: 0 turns the console off, and most of this page with it.", lo=0, hi=65535),
    K("server", "control_password", "secret", "", "Console password",
      "If set, console clients must send it first. This page reads it from the file."),
    K("server", "motd", "str", "", "Message of the day", "Shown to players who have dtclient as they join.", live="motd"),
    K("server", "chat_prefix", "str", "Server", "Chat prefix",
      "Short tag shown before server & auto-messages in the in-game chat (e.g. [Server] or [T26])."),
    K("server", "player_cap", "int", 5, "Seats",
      "Counting the server's own hidden seat: 5 keeps the game's 4 players. More than 5 is experimental "
      "(docs/re-ledger.md Q7).", live="cap", lo=2, hi=8),
    K("server", "hide_server", "bool", True, "Hide the server's own figure",
      "Keeps the server's player stowed, so nobody sees it or its name tag, and leaves its seat out of "
      "a sale's crew, so one player is paid as one.", live="hide"),
    K("server", "ban_file", "str", "bans.txt", "Ban file", "Relative to the game folder."),
    K("server", "log_file", "str", "dtserver.log", "Server log", "Relative to the game folder."),
    K("server", "log_max_mb", "int", 20, "Server log size limit (MB)", lo=1, hi=10000),
    K("server", "gns_dll", "str", "GameNetworkingSockets.dll", "GameNetworkingSockets DLL"),
    K("server", "stdin_console", "bool", True, "Read console commands from standard input"),
    K("server", "data_dir", "str", "serverdata", "Data folder",
      "Where the game keeps saves, its settings and logs, relative to the game folder. Empty = %APPDATA%."),
    K("steam", "app_id", "int", 5275590, "Steam app ID", lo=1),
    K("steam", "build_id", "int", 0, "Game build ID",
      "Must match the players' game build or they are refused. 0 = read it from the Steam app manifest.", lo=0),
    K("steam", "beta_name", "str", "", "Beta branch name"),
    K("steam", "language", "str", "english", "Language"),
    K("net", "map_address_only_players", "bool", True, "Give unverified players an address-based SteamID"),
    K("net", "connect_timeout_ms", "int", 10000, "Connect timeout (ms)", lo=1000, hi=600000),
    K("net", "connected_timeout_ms", "int", 20000, "Connection timeout (ms)", lo=1000, hi=600000),
    K("net", "send_rate_min", "int", 0, "Min send rate (bytes/s)",
      "GNS floor per player (0 = GNS default). Example: 524288 (512 KB/s).", lo=0, hi=67108864),
    K("net", "send_rate_max", "int", 0, "Max send rate (bytes/s)",
      "GNS ceiling per player (0 = GNS default). Example: 4194304 (4 MB/s) for faster terrain & mod sync.", lo=0, hi=67108864),
    K("net", "send_buffer_size", "int", 0, "Send buffer size (bytes)",
      "GNS per-connection buffer (0 = GNS default, 512 KB). Example: 4194304 (4 MB) to avoid drops during digging bursts.", lo=0, hi=67108864),
    K("net", "nagle_time_us", "int", -1, "Nagle delay (microseconds)",
      "Packet coalescing delay (-1 = GNS default 5000 us, 0 = off, 1000 = 1 ms).", lo=-1, hi=100000),
    K("host", "site", "str", "", "Site",
      "Opened and hosted straight from start-up, with no menus. A built-in site's name (flower_hill, "
      "valley) or a path to a site's .toml. Empty = the game starts at its menu."),
    K("host", "save", "str", "", "Save",
      "Empty or latest = the site's latest save; new = start the site over; or a save file's name."),
    K("render", "offscreen", "bool", True, "Offscreen",
      "The game's own offscreen mode: a hidden window, nothing shown, no sound."),
    K("render", "draw", "bool", False, "Draw",
      "Off: the game's draw calls do nothing, so only the soil and grain simulation reach the GPU, and a "
      "CPU (llvmpipe) can carry it. Turn on only to watch the server over VNC."),
    K("render", "max_fps", "int", 30, "Frames a second",
      "Offscreen pacing. The game runs at most 2 ticks a frame, so below half the tick rate the "
      "simulation slows. 0 = the game's own 60.", lo=0, hi=240),
    K("render", "low_settings", "bool", True, "Lowest graphics",
      "Offscreen: write a small window and the lowest graphics into the game's settings at every start."),
    K("autohost", "enabled", "bool", False, "Host through the menus",
      "Replays recorded clicks to host. Not needed when [host] site is set."),
    K("autohost", "start_delay_s", "int", 20, "Start delay (s)", lo=0, hi=3600),
    K("autohost", "step_delay_ms", "int", 750, "Pause after each step (ms)", lo=0, hi=60000),
    K("autohost", "retry_after_s", "int", 120, "Retry after (s)", "0 = never retry.", lo=0, hi=86400),
    K("autohost", "record", "bool", False, "Record steps", "Log your own clicks and keys over VNC as steps."),
    K("autohost", "steps", "list", [], "Steps", "One per line: click:x,y  wait:ms  key:NAME"),
    K("map", "enabled", "bool", True, "Site map on",
      "The site map page (DT_MAP_PORT, 8090) and what the server writes for it: the ground, trees, rocks, "
      "machines and players. Off, the server reads and writes nothing for it and the page only says it is off. "
      "Applies at once.", live="map"),
    K("map", "interval_s", "int", 2, "Machines and players every (s)", lo=1, hi=60),
    K("map", "ground_interval_s", "int", 2, "Ground, trees and rocks every (s)",
      "Read a few rows a frame; written only when something changed. Raise it on a big site if the tick suffers.",
      lo=1, hi=3600),
    K("map", "ground_cell_m", "float", 1.0, "Ground detail (m)",
      "The map's ground grid. Coarser on big sites: the server keeps it under 1,200,000 points either way.",
      lo=0.25, hi=8),
    K("autosave", "interval_min", "int", 0, "Autosave interval (min)",
      "Not available yet (docs/re-ledger.md Q5). The game already saves every 5 minutes and as it closes.", lo=0, hi=1440),
    K("asphalt", "enabled", "bool", False, "Workable asphalt patch",
      "Optional in-memory patch (asphalt_patch.cpp). Note: requires the matching paver/asphalt mod and client-side loader/mod support. Keep off for pure vanilla servers."),
    K("messages", "enabled", "bool", False, "Auto-messages enabled",
      "Send periodic server announcements to connected dtclient players while hosting."),
    K("messages", "random", "bool", False, "Random order",
      "Pick shared-interval messages in random order instead of sequentially."),
    K("messages", "interval_min", "int", 30, "Default interval (min)",
      "Minutes between automatic messages without their own timer (only sent while at least 1 player is online).", lo=1, hi=1440),
    K("messages", "list", "list", [], "Messages",
      "Add messages with +. Leave minutes empty to use the default interval, or set an individual minute timer per message."),
    K("autorestart", "enabled", "bool", False, "Scheduled restarts",
      "Automatically restart the server at the configured local time(s) (handled by dtmanager.py)."),
    K("autorestart", "time", "str", "04:00", "Restart time(s) (HH:MM)",
      "One or more 24h local times, comma-separated, e.g. '04:00' or '00:00, 06:00, 12:00, 18:00' (short '12' = '12:00')."),
    K("autorestart", "warn_schedule", "str", "15, 5, 1", "Warning minutes before restart",
      "Comma-separated minutes before each restart to warn players, e.g. '15, 5, 1' or '30, 10, 5, 1'."),
    K("autorestart", "warn_message", "str", "Scheduled server restart in {min} min", "Warning message",
      "Text sent to players before the restart. Use {min} for the remaining minutes."),
    K("autorestart", "restart_reason", "str", "Scheduled server restart", "Restart reason",
      "Shown during the final 30 s countdown and reconnect notice."),
]
SCHEMA_BY_ID = {k["id"]: k for k in SCHEMA}
SECTIONS = {
    "server": "Server", "host": "Hosted site", "render": "Headless running", "net": "Network",
    "steam": "Steam", "autohost": "Autohost (menu clicks)", "autosave": "Autosave", "map": "Site map",
    "messages": "Auto-Messages", "autorestart": "Auto-Restart",
    "asphalt": "Asphalt (Mod)",
}

# Game settings (settings.machine.toml) that [render] low_settings rewrites at every start.
LOW_SETTINGS_KEYS = {"width", "height", "fullscreen", "graphics", "render_scale", "mirrors"}
GAME_SETTING_HELP = {
    "tick_hz": "Simulation ticks a second; the game's default is 60. The game runs at most 2 ticks a frame, "
               "so [render] max_fps must be at least half of this.",
    "keep_speed": "", "graphics": "", "render_scale": "",
}
PLAYER_SIDE = {"volume", "ambience", "music", "mouse", "invert_look", "ui_scale", "language", "follow_bucket",
               "chase_follow_bucket", "excavator_follow_bucket", "excavator_hammer_toggle", "wheel_lock",
               "drive_throw"}

# The main menu's "THE GAME'S SITES" in build 27140130. (The exe also names
# sites/crossroads/crossroads.toml, but that file is not in data.pack: the game exits.)
BUILTIN_SITES = [("flower_hill", "Flower Hill"), ("valley", "Valley")]
SAVE_NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9 _.\-]{0,150}\.save$")
BACKUP_STAMP = re.compile(r"-\d{8}-\d{6}(?:-\d+)?(?=\.save$)")


# ---- TOML that keeps its comments ---------------------------------------------------------------
def split_comment(line: str) -> tuple[str, str]:
    q = None
    i = 0
    while i < len(line):
        ch = line[i]
        if q:
            if ch == "\\" and q == '"':
                i += 2
                continue
            if ch == q:
                q = None
        elif ch in "\"'":
            q = ch
        elif ch == "#":
            return line[:i], line[i:]
        i += 1
    return line, ""


def bracket_depth(code: str) -> int:
    d = 0
    q = None
    i = 0
    while i < len(code):
        ch = code[i]
        if q:
            if ch == "\\" and q == '"':
                i += 2
                continue
            if ch == q:
                q = None
        elif ch in "\"'":
            q = ch
        elif ch == "[":
            d += 1
        elif ch == "]":
            d -= 1
        i += 1
    return d


def toml_str(s: str) -> str:
    return json.dumps(s, ensure_ascii=False)


def toml_value(kind: str, v) -> str:
    if kind == "bool":
        return "true" if v else "false"
    if kind == "int":
        return str(int(v))
    if kind == "float":
        return f"{float(v):.3f}"
    if kind == "list":
        return "[\n" + "".join(f"  {toml_str(x)},\n" for x in v) + "]" if v else "[]"
    return toml_str(str(v))


class TomlEditor:
    """Changes values in a TOML file line by line, so its comments and layout stay."""

    SECTION = re.compile(r"^\s*\[\s*([A-Za-z0-9_\-.]+)\s*\]\s*(#.*)?$")
    KEY = re.compile(r"^\s*([A-Za-z0-9_\-]+)\s*=")

    def __init__(self, text: str):
        self.lines = text.splitlines()

    def text(self) -> str:
        return "\n".join(self.lines) + "\n"

    def _scan(self):
        headers = {"": -1}
        keys = {}
        cur = ""
        i = 0
        while i < len(self.lines):
            line = self.lines[i]
            m = self.SECTION.match(line)
            if m:
                cur = m.group(1)
                headers[cur] = i
                i += 1
                continue
            code, _ = split_comment(line)
            km = self.KEY.match(code)
            if km:
                start = i
                depth = bracket_depth(code[km.end():])
                while depth > 0 and i + 1 < len(self.lines):
                    i += 1
                    depth += bracket_depth(split_comment(self.lines[i])[0])
                keys[(cur, km.group(1))] = (start, i)
            i += 1
        return headers, keys

    def set(self, section: str, key: str, value: str) -> None:
        headers, keys = self._scan()
        new = f"{key} = {value}".split("\n")
        if (section, key) in keys:
            s, e = keys[(section, key)]
            old = self.lines[s]
            indent = old[: len(old) - len(old.lstrip())]
            new[0] = indent + new[0]
            if s == e and len(new) == 1:
                code, comment = split_comment(old)
                if comment:
                    col = len(code.rstrip())
                    pad = max(len(code) - len(new[0]), 2) if len(code) > col else 2
                    new[0] = new[0] + " " * pad + comment
            self.lines[s:e + 1] = new
            return
        if section not in headers:
            if self.lines and self.lines[-1].strip():
                self.lines.append("")
            if section:
                self.lines.append(f"[{section}]")
            self.lines.extend(new)
            return
        ends = [e for (sec, _), (_, e) in keys.items() if sec == section]
        at = (max(ends) if ends else headers[section]) + 1
        self.lines[at:at] = new


def read_text(path: str) -> str:
    with open(path, encoding="utf-8") as f:
        return f.read()


def write_atomic(path: str, data: bytes | str, keep_previous: bool = False) -> None:
    if isinstance(data, str):
        data = data.encode("utf-8")
    tmp = f"{path}.tmp-{secrets.token_hex(4)}"
    with open(tmp, "wb") as f:
        f.write(data)
    if keep_previous and os.path.exists(path):
        shutil.copy2(path, path + ".prev")
    os.replace(tmp, path)


def load_config() -> dict:
    try:
        with open(CONFIG, "rb") as f:
            return tomllib.load(f)
    except FileNotFoundError:
        return {}


def cfg_get(cfg: dict, key_id: str):
    sec, key = key_id.split(".", 1)
    v = cfg.get(sec, {}).get(key)
    return SCHEMA_BY_ID[key_id]["default"] if v is None else v


# ---- where the game keeps its data ---------------------------------------------------------------
def windows_to_unix(p: str) -> str:
    if os.name == "nt":
        return p if os.path.isabs(p) else os.path.join(GAME, p)
    m = re.match(r"^([A-Za-z]):[\\/](.*)$", p)
    if not m:
        return os.path.join(GAME, p.replace("\\", "/"))
    drive, rest = m.group(1).lower(), m.group(2).replace("\\", "/")
    if drive == "z":
        return "/" + rest
    prefix = os.environ.get("WINEPREFIX", os.path.expanduser("~/.wine"))
    return os.path.join(prefix, f"drive_{drive}", rest)


def unix_to_windows(p: str) -> str:
    if os.name == "nt":
        return os.path.abspath(p)
    return "Z:" + os.path.abspath(p).replace("/", "\\")


def site_display_name(site: str) -> str:
    """Short human-readable name for a built-in site id or custom site .toml path."""
    s = (site or "").strip()
    if not s:
        return ""
    builtin = dict(BUILTIN_SITES).get(s)
    if builtin:
        return builtin
    if os.name == "nt" and re.match(r"^[Zz]:[A-Za-z]:[\\/]", s):
        s = s[2:]
    if "/" in s or "\\" in s or s.lower().endswith(".toml"):
        try:
            local = windows_to_unix(s)
            if os.path.isfile(local):
                with open(local, "r", encoding="utf-8", errors="replace") as f:
                    for _ in range(15):
                        line = f.readline()
                        if not line:
                            break
                        m = re.match(r'^\s*name\s*=\s*"([^"]+)"', line)
                        if m:
                            return m.group(1).strip()
        except OSError:
            pass
        base = re.split(r"[\\/]", s)[-1]
        if base.lower().endswith(".toml"):
            base = base[:-5]
        return base or s
    return s


def data_home(cfg: dict) -> str | None:
    dd = cfg_get(cfg, "server.data_dir")
    if dd:
        root = windows_to_unix(dd)
    else:
        prefix = os.environ.get("WINEPREFIX", os.path.expanduser("~/.wine"))
        root = os.path.join(prefix, "drive_c", "users", getpass.getuser(), "AppData", "Roaming")
    try:
        account = int(ipaddress.IPv4Address(cfg_get(cfg, "server.public_ip")))
    except ValueError:
        return None
    return os.path.join(root, "Dirt Town", str(account))


# ---- the shim's console --------------------------------------------------------------------------
class ConsoleError(Exception):
    pass


def console_call(port: int, password: str, line: str, timeout: float = 15.0) -> str:
    line = line.replace("\r", " ").replace("\n", " ").strip()[:2000]
    if not port:
        raise ConsoleError("the console is off (control_port = 0)")
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=3) as s:
            s.settimeout(timeout)
            buf = b""

            def reply() -> str:
                nonlocal buf
                while True:
                    if buf.startswith(b".\n"):
                        buf = buf[2:]
                        return ""
                    i = buf.find(b"\n.\n")
                    if i >= 0:
                        out, buf = buf[:i], buf[i + 3:]
                        return out.decode("utf-8", "replace")
                    chunk = s.recv(65536)
                    if not chunk:
                        raise ConsoleError("the console closed the connection")
                    buf += chunk

            if password:
                s.sendall(f"auth {password}\n".encode())
                if reply() != "ok":
                    raise ConsoleError("the console refused the password in dtserver.toml")
            s.sendall((line + "\n").encode())
            return reply()
    except OSError as e:
        raise ConsoleError(f"the console is not reachable on 127.0.0.1:{port} ({e})") from None


# ---- CPU and GPU use ----------------------------------------------------------------------------
DEVICE_LINE = re.compile(r"Found device: (.+) \([^()]*\)\s*$")
FDINFO_UNITS = {"B": 1, "KiB": 1 << 10, "MiB": 1 << 20, "GiB": 1 << 30}


def cpu_limit() -> float:
    """The CPUs the server may use: its CPU affinity, capped by a cgroup v2 quota (docker --cpus)."""
    try:
        n = float(len(os.sched_getaffinity(0)))
    except (AttributeError, OSError):
        n = float(os.cpu_count() or 1)
    try:
        quota, period = read_text("/sys/fs/cgroup/cpu.max").split()[:2]
        if quota != "max":
            n = min(n, int(quota) / int(period))
    except (OSError, ValueError):
        pass
    return round(n, 2)


def fdinfo_bytes(v: str) -> int:
    num, _, unit = v.partition(" ")
    return int(num) * FDINFO_UNITS.get(unit.strip() or "B", 1)


def drm_clients(pid: int) -> tuple[dict, bool]:
    """The GPU clients a process holds open, as the kernel's DRM fdinfo reports them (busy time per
    engine and memory; i915, xe and amdgpu), keyed by (PCI device, client id) so a client open on
    several file descriptors counts once. Also whether it has the NVIDIA driver open, which
    reports nothing there."""
    out, nvidia = {}, False
    try:
        fds = os.listdir(f"/proc/{pid}/fd")
    except OSError:
        return out, nvidia
    for fd in fds:
        try:
            target = os.readlink(f"/proc/{pid}/fd/{fd}")
            if target.startswith("/dev/nvidia"):
                nvidia = True
                continue
            if not target.startswith("/dev/dri/"):
                continue
            text = read_text(f"/proc/{pid}/fdinfo/{fd}")
        except OSError:
            continue
        kv = {}
        for line in text.splitlines():
            k, sep, v = line.partition(":")
            if sep and k.startswith("drm-"):
                kv[k[4:]] = v.strip()
        if "client-id" in kv:
            out.setdefault((kv.get("pdev", ""), kv["client-id"]), kv)
    return out, nvidia


def nvidia_usage(name: str | None) -> dict | None:
    """The whole GPU's use from nvidia-smi, when the container has it (NVIDIA's "utility"
    capability). Not tried on an NVIDIA card yet."""
    if not shutil.which("nvidia-smi"):
        return {"name": name, "driver": "nvidia", "scope": "gpu", "busy": None, "engines": {}, "vram_mb": 0,
                "shared_mb": 0}
    try:
        out = subprocess.run(["nvidia-smi", "--query-gpu=name,utilization.gpu,memory.used",
                              "--format=csv,noheader,nounits"], capture_output=True, text=True, timeout=3,
                             check=True).stdout.splitlines()[0]
        gname, util, mem = (x.strip() for x in out.rsplit(",", 2))
        return {"name": name or gname, "driver": "nvidia", "scope": "gpu", "busy": float(util), "engines": {},
                "vram_mb": int(float(mem)), "shared_mb": 0}
    except (OSError, subprocess.SubprocessError, ValueError, IndexError):
        return {"name": name, "driver": "nvidia", "scope": "gpu", "busy": None, "engines": {}, "vram_mb": 0,
                "shared_mb": 0}


# ---- the server process -------------------------------------------------------------------------
# A console silent this long while the server's processes use no CPU means the game froze. Loading
# a big site keeps the console silent for about a minute, but busy.
FROZEN_AFTER_S = int(os.environ.get("DT_FROZEN_S", "120"))


class Busy(Exception):
    pass


class Supervisor:
    def __init__(self):
        self.lock = threading.RLock()
        self.proc: subprocess.Popen | None = None
        self.state = "stopped"
        self.want_running = env_flag("DT_AUTOSTART", True)
        self.auto_restart = env_flag("DT_AUTO_RESTART", True)
        self.started_at = None
        self.last_exit = None
        self.restarts = 0
        self.backoff = 5
        self.next_start_at = None
        self.stop_requested = False
        self.console_cfg = (27017, "")
        self.output = collections.deque(maxlen=4000)
        self.job = None
        self.last_job = None
        self.status = None  # the console's json reply, refreshed by the poller
        self.status_error = "the server is not running"
        self.status_at = 0.0
        self.pending_game_settings: dict = {}
        self.usage = {"cpu_cores": None, "cpu_percent": None, "cpus": cpu_limit(), "rss_mb": None, "processes": 0,
                      "gpu": None}
        self._last_cpu = None
        self._last_gpu = None
        self.gpu_name = None  # from the game's "Found device" lines
        self.kill_reason = None  # set when the manager ends a crashed or frozen game
        self.unresponsive_since = None  # when the console stopped answering
        self.idle_since = None  # when the server's processes stopped using CPU
        self._ar_last_check = 0.0
        self._ar_warned: set[tuple[str, int, int]] = set()
        self._ar_done_slots: set[tuple[str, int]] = set()
        threading.Thread(target=self._loop, name="supervise", daemon=True).start()
        threading.Thread(target=self._poll, name="poll", daemon=True).start()

    # -- running and stopping
    def _spawn(self) -> None:
        cfg = load_config()
        self.console_cfg = (int(cfg_get(cfg, "server.control_port")), str(cfg_get(cfg, "server.control_password")))
        self._apply_pending_game_settings(cfg)
        log(f"starting the server ({RUN})")
        self.proc = subprocess.Popen([RUN], cwd=GAME, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, start_new_session=True)
        self.state = "starting"
        self.started_at = time.time()
        self.next_start_at = None
        self.stop_requested = False
        self.status = None
        self.gpu_name = None
        self._last_gpu = None
        threading.Thread(target=self._pump, args=(self.proc,), name="output", daemon=True).start()

    def _pump(self, proc: subprocess.Popen) -> None:
        for raw in iter(proc.stdout.readline, b""):
            line = raw.decode("utf-8", "replace").rstrip("\r\n")
            self.output.append(line)
            print(line, flush=True)
            # DXVK lists the Vulkan devices: "Found device: Intel(R) Arc(tm) A770 Graphics (DG2) (driver)".
            m = DEVICE_LINE.search(line)
            if m and "llvmpipe" not in m.group(1).lower() and not self.gpu_name:
                self.gpu_name = re.sub(r"\s*\((?:R|TM)\)", "", m.group(1), flags=re.I)

    def _on_exit(self, rc: int) -> None:
        up = time.time() - (self.started_at or time.time())
        self.last_exit = {"code": rc, "at": time.time(), "uptime_s": round(up), "requested": self.stop_requested}
        self.proc = None
        self.status = None
        self.status_error = "the server is not running"
        if self.stop_requested:
            self.state = "stopped"
            log(f"the server stopped (exit status {rc})")
        else:
            self.state = "exited"
            fatal = last_fatal(load_config(), self.started_at or 0) or self.kill_reason or ""
            self.last_exit["fatal"] = fatal
            log(f"the server exited by itself (status {rc}) after {up:.0f} s" + (f": {fatal}" if fatal else ""))
            if self.want_running and self.auto_restart:
                self.backoff = 5 if up > 600 else min(self.backoff * 2, 120)
                self.next_start_at = time.time() + self.backoff
                self.restarts += 1
                log(f"starting it again in {self.backoff} s")
        self.stop_requested = False
        self.kill_reason = None
        self.unresponsive_since = self.idle_since = None

    def _loop(self) -> None:
        while True:
            time.sleep(0.5)
            with self.lock:
                p = self.proc
                if p is not None and p.poll() is not None:
                    self._on_exit(p.returncode)
                if (self.proc is None and self.want_running and self.job is None
                        and (self.next_start_at is None or time.time() >= self.next_start_at)):
                    if not self._ready():
                        continue
                    try:
                        self._spawn()
                    except OSError as e:
                        log(f"cannot start the server: {e}")
                        self.state = "exited"
                        self.next_start_at = time.time() + 30
            if time.time() - self._ar_last_check >= 15.0:
                self._ar_last_check = time.time()
                self._check_autorestart()

    @staticmethod
    def _parse_restart_times(raw: str) -> list[int]:
        """Parse comma-separated 24h times ('04:00', '12', '0, 6, 12, 18') into minutes since midnight."""
        out: list[int] = []
        for token in str(raw or "").replace(";", ",").split(","):
            t = token.strip()
            if not t:
                continue
            try:
                if ":" in t:
                    h_s, m_s = t.split(":", 1)
                    th, tm = int(h_s.strip()), int(m_s.strip())
                else:
                    th, tm = int(t), 0
                if 0 <= th <= 23 and 0 <= tm <= 59:
                    out.append(th * 60 + tm)
            except ValueError:
                continue
        return sorted(set(out))

    @staticmethod
    def _parse_warn_schedule(raw: str) -> list[int]:
        out: list[int] = []
        for token in str(raw or "15, 5, 1").replace(";", ",").split(","):
            t = token.strip()
            if not t:
                continue
            try:
                v = int(t)
                if 1 <= v <= 120:
                    out.append(v)
            except ValueError:
                continue
        return sorted(set(out), reverse=True)

    def _check_autorestart(self) -> None:
        try:
            cfg = load_config()
            if not cfg_get(cfg, "autorestart.enabled"):
                return
            targets = self._parse_restart_times(str(cfg_get(cfg, "autorestart.time") or "04:00"))
            if not targets:
                return
            warn_points = self._parse_warn_schedule(str(cfg_get(cfg, "autorestart.warn_schedule") or "15, 5, 1"))
            warn_tpl = str(cfg_get(cfg, "autorestart.warn_message") or "Scheduled server restart in {min} min").strip()
            restart_reason = str(cfg_get(cfg, "autorestart.restart_reason") or "Scheduled server restart").strip()
        except Exception:
            return
        with self.lock:
            if self.proc is None or self.proc.poll() is not None or self.job is not None:
                return
            port, pw = self.console_cfg
        now = time.localtime()
        today = time.strftime("%Y-%m-%d", now)
        now_m = now.tm_hour * 60 + now.tm_min
        for tgt_m in targets:
            diff = tgt_m - now_m
            if diff < 0:
                continue
            if diff == 0:
                if (today, tgt_m) in self._ar_done_slots:
                    continue
                self._ar_done_slots.add((today, tgt_m))
                log(f"scheduled auto-restart at {tgt_m // 60:02d}:{tgt_m % 60:02d}")
                try:
                    self.with_server_stopped("scheduled restart", lambda: None, True, 30, restart_reason)
                except Busy:
                    pass
                return
            for wm in warn_points:
                if diff == wm and (today, tgt_m, wm) not in self._ar_warned:
                    self._ar_warned.add((today, tgt_m, wm))
                    msg = warn_tpl.replace("{min}", str(wm))
                    try:
                        if port:
                            console_call(port, pw, f"say {msg}", timeout=5.0)
                    except Exception:
                        pass
                    log(f"auto-restart warning ({tgt_m // 60:02d}:{tgt_m % 60:02d}): {msg}")

    def _ready(self) -> bool:
        """The shim refuses to start without a public IPv4 address: wait for one instead."""
        try:
            ipaddress.IPv4Address(cfg_get(load_config(), "server.public_ip"))
        except (ValueError, OSError, tomllib.TOMLDecodeError):
            if self.state != "setup":
                log("waiting for [server] public_ip in dtserver.toml (the Settings tab) before starting")
            self.state = "setup"
            return False
        if self.state == "setup":
            self.state = "stopped"
        return True

    def running(self) -> bool:
        with self.lock:
            return self.proc is not None and self.proc.poll() is None

    def start(self) -> None:
        with self.lock:
            self.want_running = True
            self.next_start_at = None
            self.backoff = 5
            if self.proc is None and self._ready():
                self._spawn()

    def _kill_group(self, sig) -> None:
        p = self.proc
        if p is None:
            return
        try:
            if os.name == "nt":
                p.terminate()
            else:
                os.killpg(p.pid, sig)
        except (ProcessLookupError, PermissionError, OSError):
            pass

    def stop(self, seconds: int = 10, reason: str = "the server is restarting") -> None:
        """Warns players, has the shim close the game (which saves it), and waits for it to exit."""
        with self.lock:
            self.want_running = False
            self.next_start_at = None
            p = self.proc
            if p is None:
                return
            self.stop_requested = True
            self.state = "stopping"
        try:
            console_call(*self.console_cfg, f"stop {int(seconds)} {reason}")
            log(f"stop sent to the console ({seconds} s warning)")
            limit = seconds + 90
        except ConsoleError as e:
            log(f"{e}; ending the server's processes")
            self._kill_group(signal.SIGTERM)
            limit = 20
        try:
            p.wait(timeout=limit)
        except subprocess.TimeoutExpired:
            log("the server did not exit in time; killing it")
            self._kill_group(getattr(signal, "SIGKILL", signal.SIGTERM))
            if os.name == "nt":
                p.kill()
            else:
                subprocess.run(["wineserver", "-k"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            p.wait(timeout=30)
        with self.lock:  # let the supervise loop record the exit before anything starts again
            if self.proc is p:
                self._on_exit(p.returncode)

    def kill(self) -> None:
        with self.lock:
            self.want_running = False
            self.next_start_at = None
            if self.proc is None:
                return
            self.stop_requested = True
            self.state = "stopping"
            log("killing the server without saving")
            self._kill_group(signal.SIGKILL)
        subprocess.run(["wineserver", "-k"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)

    # -- jobs: one at a time, in the background
    def run_job(self, title: str, fn) -> None:
        with self.lock:
            if self.job:
                raise Busy(f"busy: {self.job}")
            self.job = title

        def go():
            try:
                fn()
                self.last_job = {"title": title, "ok": True, "error": "", "at": time.time()}
            except Exception as e:  # noqa: BLE001 - reported on the page
                log(f"{title} failed: {e}")
                self.last_job = {"title": title, "ok": False, "error": str(e), "at": time.time()}
            finally:
                with self.lock:
                    self.job = None

        threading.Thread(target=go, name="job", daemon=True).start()

    def with_server_stopped(self, title: str, op, restart: bool, seconds: int, reason: str) -> None:
        """Runs op with the server stopped when it is running and restart is asked for."""

        def fn():
            if restart and self.running():
                self.stop(seconds, reason)
            op()
            if restart:  # "restart now" on a stopped server starts it
                self.start()

        self.run_job(title, fn)

    # -- what the page shows
    def _kill_dead(self, reason: str) -> None:
        """Ends a game that crashed or froze. The supervise loop then records the exit, with the
        reason, and starts it again like any other exit it did not ask for."""
        with self.lock:
            if self.proc is None or self.stop_requested or self.kill_reason:
                return
            self.kill_reason = reason
        log(f"{reason}; ending it so it can start again")
        self._kill_group(signal.SIGKILL)
        subprocess.run(["wineserver", "-k"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)

    def _watch(self, answered: bool) -> None:
        """A crash leaves the game up behind an invisible error box: hosting as far as the shim's
        server-browser answer goes, but no one can join. Catch that from the game's log, and a
        freeze from a console that stays silent while the processes use no CPU."""
        now = time.time()
        crash = game_crash(load_config(), self.started_at or now)
        if crash:
            self._kill_dead(f"the game crashed ({crash})")
            return
        cores = self.usage.get("cpu_cores")
        self.idle_since = (self.idle_since or now) if cores is not None and cores < 0.05 else None
        self.unresponsive_since = None if answered else (self.unresponsive_since or now)
        if (self.unresponsive_since and now - self.unresponsive_since > FROZEN_AFTER_S
                and self.idle_since and now - self.idle_since > min(60, FROZEN_AFTER_S / 2)):
            self._kill_dead(f"the game stopped answering for {now - self.unresponsive_since:.0f} s and uses no CPU")

    def _poll(self) -> None:
        while True:
            time.sleep(2)
            self._sample_usage()
            if not self.running():
                self.unresponsive_since = self.idle_since = None
                continue
            answered = False
            try:
                st = json.loads(console_call(*self.console_cfg, "json", timeout=6))
                answered = True
                began = False
                with self.lock:
                    self.status, self.status_error, self.status_at = st, "", time.time()
                    if self.state == "starting" and st.get("hosting"):
                        self.state = "running"
                        began = True
                    if self.state == "running" and not st.get("hosting"):
                        self.state = "starting"
                if began:
                    self._fresh_start_done()
            except (ConsoleError, ValueError) as e:
                with self.lock:
                    self.status_error = str(e) if not isinstance(e, ValueError) else "the console's reply was not JSON (an older shim?)"
                    if time.time() - self.status_at > 15:
                        self.status = None
            try:
                self._watch(answered)
            except Exception as e:  # noqa: BLE001 - the watch must never stop the poller
                log(f"watch: {e}")

    @staticmethod
    def _fresh_start_done() -> None:
        """[host] save = "new" is for one start: once the fresh site is hosted, later starts
        continue it (the game saves it every 5 minutes and as it closes) instead of wiping it."""
        try:
            if cfg_get(load_config(), "host.save") != "new":
                return
            ed = TomlEditor(read_text(CONFIG))
            ed.set("host", "save", toml_str(""))
            tomllib.loads(ed.text())
            write_atomic(CONFIG, ed.text(), keep_previous=True)
            log("[host] save = 'new' was for this start; later starts continue the site's latest save")
        except (OSError, ValueError, tomllib.TOMLDecodeError) as e:
            log(f"could not set [host] save back to the latest save: {e}")

    def _sample_usage(self) -> None:
        p = self.proc
        if p is None or not os.path.isdir("/proc"):
            self.usage = {"cpu_cores": None, "cpu_percent": None, "cpus": cpu_limit(), "rss_mb": None,
                          "processes": 0, "gpu": None}
            self._last_cpu = self._last_gpu = None
            return
        ticks = rss = n = 0
        pids = []
        uid = os.getuid()
        page = os.sysconf("SC_PAGE_SIZE")
        for d in os.listdir("/proc"):
            if not d.isdigit() or int(d) == os.getpid():
                continue
            try:
                if os.stat(f"/proc/{d}").st_uid != uid:
                    continue
                with open(f"/proc/{d}/stat", "rb") as f:
                    st = f.read().decode("latin-1")
                comm = st[st.index("(") + 1: st.rindex(")")]
                rest = st[st.rindex(")") + 2:].split()
                if int(rest[3]) != p.pid and not comm.startswith("wineserver"):
                    continue
                ticks += int(rest[11]) + int(rest[12])
                rss += int(rest[21]) * page
                n += 1
                pids.append(int(d))
            except (OSError, ValueError, IndexError):
                continue
        now = time.time()
        cores = None
        if self._last_cpu:
            dt_wall = now - self._last_cpu[0]
            if dt_wall > 0:
                cores = max(0.0, (ticks - self._last_cpu[1]) / os.sysconf("SC_CLK_TCK") / dt_wall)
        self._last_cpu = (now, ticks)
        cpus = cpu_limit()
        self.usage = {"cpu_cores": None if cores is None else round(cores, 2),
                      "cpu_percent": None if cores is None else round(100 * cores / cpus, 1), "cpus": cpus,
                      "rss_mb": round(rss / 1048576), "processes": n, "gpu": self._sample_gpu(pids, now)}

    def _sample_gpu(self, pids: list, now: float) -> dict | None:
        """This server's share of the GPU, from the kernel's DRM fdinfo (i915, xe, amdgpu), or the
        whole GPU from nvidia-smi. None when the game has no GPU open (llvmpipe)."""
        clients, nvidia = {}, False
        for pid in pids:
            c, nv = drm_clients(pid)
            clients.update(c)
            nvidia = nvidia or nv
        if not clients:
            self._last_gpu = None
            return nvidia_usage(self.gpu_name) if nvidia else None
        counters, cap, vram, shared, driver = {}, {}, 0, 0, ""
        for ckey, kv in clients.items():
            driver = driver or kv.get("driver", "")
            for k, v in kv.items():
                try:
                    if k.startswith("engine-capacity-"):
                        cap[k[16:]] = int(v)
                    elif k.startswith(("engine-", "cycles-", "total-cycles-")):
                        counters[(ckey, k)] = int(v.split()[0])
                    elif re.fullmatch(r"resident-local\d+", k):
                        vram += fdinfo_bytes(v)
                    elif re.fullmatch(r"resident-system\d+", k):
                        shared += fdinfo_bytes(v)
                except (ValueError, IndexError):
                    continue
        engines = None
        if self._last_gpu and now > self._last_gpu[0]:
            dt_ns = (now - self._last_gpu[0]) * 1e9
            prev = self._last_gpu[1]
            delta = collections.defaultdict(int)
            for (ckey, k), val in counters.items():
                if (ckey, k) in prev:  # a client that just appeared has no baseline yet
                    delta[k] += max(0, val - prev[(ckey, k)])
            engines = {}
            for k, d in delta.items():
                if k.startswith("engine-"):  # busy nanoseconds (i915, amdgpu)
                    eng = k[7:]
                    engines[eng] = 100 * d / (dt_ns * cap.get(eng, 1))
                elif k.startswith("cycles-"):  # busy cycles against the GPU's own clock (xe)
                    eng = k[7:]
                    total = delta.get("total-cycles-" + eng, 0)
                    if total:
                        engines[eng] = 100 * d / (total * cap.get(eng, 1))
            engines = {e: round(min(100.0, v), 1) for e, v in sorted(engines.items())}
        self._last_gpu = (now, counters)
        return {"name": self.gpu_name, "driver": driver, "scope": "server",
                "busy": max(engines.values()) if engines else None, "engines": engines or {},
                "vram_mb": round(vram / 1048576), "shared_mb": round(shared / 1048576)}

    # -- game settings wait for the next start, in case the game writes its own on the way out
    def _apply_pending_game_settings(self, cfg: dict) -> None:
        if not self.pending_game_settings:
            return
        try:
            write_game_settings(cfg, self.pending_game_settings)
            log(f"game settings written: {', '.join(sorted(self.pending_game_settings))}")
            self.pending_game_settings = {}
        except OSError as e:
            log(f"cannot write the game's settings: {e}")


SUP: Supervisor  # set in main()


# ---- game settings (settings.machine.toml) -------------------------------------------------------
def game_settings_path(cfg: dict) -> str | None:
    home = data_home(cfg)
    return os.path.join(home, "settings.machine.toml") if home else None


def read_game_settings(cfg: dict) -> dict:
    path = game_settings_path(cfg)
    if not path or not os.path.exists(path):
        return {}
    with open(path, "rb") as f:
        return tomllib.load(f)


def game_kind(v) -> str:
    if isinstance(v, bool):
        return "bool"
    if isinstance(v, int):
        return "int"
    if isinstance(v, float):
        return "float"
    return "str"


def write_game_settings(cfg: dict, values: dict) -> None:
    path = game_settings_path(cfg)
    if not path:
        raise OSError("public_ip is not an IPv4 address, so the game's data folder is unknown")
    current = read_game_settings(cfg)
    ed = TomlEditor(read_text(path) if os.path.exists(path) else "")
    for k, v in values.items():
        ed.set("", k, toml_value(game_kind(current.get(k, v)), v))
    tomllib.loads(ed.text())
    os.makedirs(os.path.dirname(path), exist_ok=True)
    write_atomic(path, ed.text())


# ---- sites and saves -----------------------------------------------------------------------------
def save_site(name: str) -> str:
    stem = name[:-5] if name.endswith(".save") else name
    return re.sub(r"\.\d+$", "", BACKUP_STAMP.sub("", stem + ".save")[:-5])


def list_dir(path: str) -> list[dict]:
    out = []
    try:
        for e in os.scandir(path):
            if e.is_file() and e.name.endswith(".save"):
                st = e.stat()
                out.append({"name": e.name, "size": st.st_size, "mtime": st.st_mtime, "site": save_site(e.name)})
    except FileNotFoundError:
        pass
    out.sort(key=lambda r: r["mtime"], reverse=True)
    return out


def find_user_sites(home: str) -> list[dict]:
    sites = []
    for top, kind in (("sites", "your site"), ("workshop", "Workshop")):
        base = os.path.join(home, top)
        if not os.path.isdir(base):
            continue
        for root, dirs, files in os.walk(base):
            if root.count(os.sep) - base.count(os.sep) > 3:
                dirs[:] = []
                continue
            for f in files:
                if f.endswith(".toml") and f[:-5] == os.path.basename(root):
                    full = unix_to_windows(os.path.join(root, f))
                    sites.append({"id": full, "label": site_display_name(full) or f[:-5], "kind": kind})
    return sites


def stamp() -> str:
    return dt.datetime.now(dt.timezone.utc).strftime("%Y%m%d-%H%M%S")


def move_to_backup(home: str, name: str) -> str | None:
    src = os.path.join(home, "saves", name)
    if not os.path.exists(src):
        return None
    os.makedirs(os.path.join(home, "backup"), exist_ok=True)
    base = f"{name[:-5]}-{stamp()}"
    dest = os.path.join(home, "backup", base + ".save")
    n = 1
    while os.path.exists(dest):
        dest = os.path.join(home, "backup", f"{base}-{n}.save")
        n += 1
    os.replace(src, dest)
    return os.path.basename(dest)


# ---- game log metrics ----------------------------------------------------------------------------
RE_TICK = re.compile(r"tick cost: (\d+) ticks, tick_ms ([\d.]+)/([\d.]+)/([\d.]+).*?, fps ([\d.]+)"
                     r"(?:, graphics (\w+) (\d+)%, (\d+)x(\d+) px)?")
RE_GPU = re.compile(r"gpu cost: (\d+) frames, .*?all_ms ([\d.]+)/([\d.]+)")
RE_FRAME = re.compile(r"frame cost: (\d+) frames, wall_ms ([\d.]+)/([\d.]+)/([\d.]+)")
RE_SENT = re.compile(r"state sent: .*?(\d+) B/s a link")


def newest_game_log(cfg: dict) -> str | None:
    home = data_home(cfg)
    if not home:
        return None
    d = os.path.join(home, "log")
    try:
        logs = [os.path.join(d, f) for f in os.listdir(d) if f.endswith(".log")]
    except FileNotFoundError:
        return None
    return max(logs, key=os.path.getmtime) if logs else None


def tail(path: str, max_lines: int, max_bytes: int = 512 * 1024) -> list[str]:
    try:
        with open(path, "rb") as f:
            f.seek(0, os.SEEK_END)
            size = f.tell()
            f.seek(max(0, size - max_bytes))
            data = f.read()
    except OSError:
        return []
    lines = data.decode("utf-8", "replace").splitlines()
    if size > max_bytes:
        lines = lines[1:]
    return lines[-max_lines:]


def last_fatal(cfg: dict, since: float) -> str:
    """The game's own reason for closing, from its run log, if it logged one after since: a crash,
    a fatal error, or a stall that never ended."""
    path = newest_game_log(cfg)
    if not path or os.path.getmtime(path) < since:
        return ""
    lines = tail(path, 400, 128 * 1024)
    for prefix in ("crash:", "fatal:"):
        for line in reversed(lines):
            if line.startswith(prefix):
                return line[:400]
    for line in reversed(lines):
        if line.startswith("hang: frames came back"):
            break
        if line.startswith("hang:"):
            return line[:400]
    return ""


def game_crash(cfg: dict, since: float) -> str:
    """The crash line of the game's run log since the server started ("crash: exception 0xc0000005
    in ..."). After logging a crash the game does not exit: it waits behind an error box that no
    one can see, so only this tells the manager it is dead."""
    path = newest_game_log(cfg)
    if not path:
        return ""
    try:
        if os.path.getmtime(path) < since:
            return ""
    except OSError:
        return ""
    for line in tail(path, 400, 128 * 1024):
        if line.startswith("crash:"):
            return line[:400]
    return ""


def game_metrics(cfg: dict) -> dict | None:
    path = newest_game_log(cfg)
    if not path:
        return None
    lines = tail(path, 400, 128 * 1024)
    m = {"log": os.path.basename(path), "age_s": round(time.time() - os.path.getmtime(path))}
    for line in reversed(lines):
        if "tick" not in m and (r := RE_TICK.search(line)):
            m["tick"] = {"ticks": int(r[1]), "mean_ms": float(r[2]), "p99_ms": float(r[3]), "max_ms": float(r[4]),
                         "fps": float(r[5]), "graphics": r[6], "scale": r[7] and int(r[7]),
                         "px": f"{r[8]}x{r[9]}" if r[8] else None}
        elif "gpu" not in m and (r := RE_GPU.search(line)):
            m["gpu"] = {"mean_ms": float(r[2]), "max_ms": float(r[3])}
        elif "frame" not in m and (r := RE_FRAME.search(line)):
            m["frame"] = {"frames": int(r[1]), "mean_ms": float(r[2]), "p99_ms": float(r[3]), "max_ms": float(r[4])}
        elif "sent" not in m and (r := RE_SENT.search(line)):
            m["sent"] = {"bytes_per_s": int(r[1])}
    return m


# ---- bans when the server is stopped -------------------------------------------------------------
def ban_path(cfg: dict) -> str:
    return windows_to_unix(cfg_get(cfg, "server.ban_file"))


def valid_ban_entry(e: str) -> bool:
    if re.fullmatch(r"\d{17}", e):
        return True
    try:
        ipaddress.IPv4Network(e, strict=False)
        return True
    except ValueError:
        return False


def web_auth_config() -> tuple[str, str]:
    """Optional HTTP Basic Auth credentials for the web manager (disabled when DT_WEB_PASS is empty)."""
    password = os.environ.get("DT_WEB_PASS", "")
    if not password:
        return "", ""
    user = os.environ.get("DT_WEB_USER", "").strip() or "admin"
    return user, password


def check_basic_auth(header_value: str | None, expected_user: str, expected_pass: str) -> bool:
    if not expected_pass:
        return True
    if not header_value or not header_value.startswith("Basic "):
        return False
    try:
        decoded = base64.b64decode(header_value[6:].strip(), validate=True).decode("utf-8")
    except (ValueError, UnicodeDecodeError):
        return False
    if ":" not in decoded:
        return False
    user, password = decoded.split(":", 1)
    user_ok = hmac.compare_digest(user.encode("utf-8"), expected_user.encode("utf-8"))
    pass_ok = hmac.compare_digest(password.encode("utf-8"), expected_pass.encode("utf-8"))
    return user_ok and pass_ok


# ---- user accounts, sessions & bot protection -----------------------------------------------------
USERS_LOCK = threading.Lock()
SESSIONS: dict[str, dict] = {}  # token -> {"user": str, "role": str, "exp": float}
LOGIN_FAILS: dict[str, list[float]] = {}  # ip -> [timestamps]
SESSION_TTL_S = 86400 * 7
RATE_WINDOW_S = 900
RATE_MAX_FAILS = 5
VALID_ROLES = ("admin", "mod")
MOD_CONSOLE_CMDS = {"say", "kick", "ban", "unban", "bans", "players", "status", "help", "map"}
ADMIN_ONLY_PATHS = {
    "/api/settings", "/api/game-settings", "/api/helper-settings", "/api/mods", "/api/mods/upload", "/api/level", "/api/users",
    "/api/saves/remove", "/api/saves/restore", "/api/saves/upload",
}


def users_path() -> str:
    return os.environ.get("DT_USERS_FILE") or os.path.join(GAME, "dtusers.json")


def hash_password(password: str) -> str:
    salt = secrets.token_bytes(16)
    iters = 260000
    dk = hashlib.pbkdf2_hmac("sha256", password.encode("utf-8"), salt, iters)
    return f"pbkdf2_sha256${iters}${salt.hex()}${dk.hex()}"


def verify_password(password: str, stored: str) -> bool:
    try:
        alg, iters_s, salt_hex, dk_hex = stored.split("$", 3)
        if alg != "pbkdf2_sha256":
            return False
        dk = hashlib.pbkdf2_hmac("sha256", password.encode("utf-8"), bytes.fromhex(salt_hex), int(iters_s))
        return hmac.compare_digest(dk.hex(), dk_hex)
    except Exception:
        return False


def load_users() -> dict[str, dict]:
    p = users_path()
    try:
        with open(p, "r", encoding="utf-8") as f:
            data = json.load(f)
        if isinstance(data, dict):
            return {k: v for k, v in data.items() if isinstance(k, str) and isinstance(v, dict) and "hash" in v}
    except (FileNotFoundError, OSError, ValueError):
        pass
    return {}


def save_users(users: dict[str, dict]) -> None:
    p = users_path()
    os.makedirs(os.path.dirname(os.path.abspath(p)), exist_ok=True)
    tmp = p + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(users, f, indent=2)
    try:
        os.chmod(tmp, 0o600)
    except OSError:
        pass
    os.replace(tmp, p)


def has_users() -> bool:
    with USERS_LOCK:
        return bool(load_users())


def rate_check(ip: str) -> int:
    """Return retry-after seconds if ip is locked out, else 0."""
    now = time.time()
    with USERS_LOCK:
        arr = [t for t in LOGIN_FAILS.get(ip, []) if now - t < RATE_WINDOW_S]
        if arr:
            LOGIN_FAILS[ip] = arr
        else:
            LOGIN_FAILS.pop(ip, None)
        if len(arr) >= RATE_MAX_FAILS:
            return max(1, int(RATE_WINDOW_S - (now - arr[0])))
        return 0


def rate_fail(ip: str) -> None:
    now = time.time()
    with USERS_LOCK:
        arr = [t for t in LOGIN_FAILS.get(ip, []) if now - t < RATE_WINDOW_S]
        arr.append(now)
        LOGIN_FAILS[ip] = arr


def rate_clear(ip: str) -> None:
    with USERS_LOCK:
        LOGIN_FAILS.pop(ip, None)


# ---- HTTP -----------------------------------------------------------------------------------------
class HttpError(Exception):
    def __init__(self, code: int, msg: str):
        super().__init__(msg)
        self.code = code


STATIC_FILES = {"/": ("index.html", "text/html; charset=utf-8"), "/app.js": ("app.js", "text/javascript; charset=utf-8"),
                "/style.css": ("style.css", "text/css; charset=utf-8")}


class Handler(http.server.BaseHTTPRequestHandler):
    server_version = f"dtmanager/{VERSION}"
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):  # quiet: the page polls
        pass

    # -- plumbing
    def _send(self, code: int, body: bytes, ctype: str, extra: dict | None = None) -> None:
        if code >= 400 and self.command == "POST":
            # The request's body may be unread: don't let it be taken for the next request.
            self.close_connection = True
            extra = dict(extra or {}, Connection="close")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        extra = dict(extra or {})
        self.send_header("Cache-Control", extra.pop("Cache-Control", "no-store"))
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy",
                         "default-src 'self'; img-src 'self' data:; style-src 'self'; frame-ancestors 'none'; base-uri 'none'")
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def _json(self, obj, code: int = 200, extra: dict | None = None) -> None:
        self._send(code, json.dumps(obj).encode(), "application/json", extra)

    def _body(self, limit: int = 1 << 20) -> bytes:
        n = int(self.headers.get("Content-Length") or 0)
        if n > limit:
            raise HttpError(413, "too large")
        return self.rfile.read(n) if n else b""

    def _json_body(self) -> dict:
        if not self.headers.get("Content-Type", "").startswith("application/json"):
            raise HttpError(415, "send JSON")
        try:
            v = json.loads(self._body() or b"{}")
        except ValueError:
            raise HttpError(400, "the body is not JSON") from None
        if not isinstance(v, dict):
            raise HttpError(400, "send a JSON object")
        return v

    def _client_ip(self) -> str:
        peer = self.client_address[0] if self.client_address else "0.0.0.0"
        if peer in ("127.0.0.1", "::1"):
            xff = self.headers.get("X-Forwarded-For", "").split(",")[0].strip()
            if xff:
                return xff
        return peer

    def _session_user(self) -> tuple[str | None, str | None]:
        raw_cookie = self.headers.get("Cookie", "")
        if raw_cookie:
            jar = http_cookies.SimpleCookie()
            try:
                jar.load(raw_cookie)
                m = jar.get("dt_session")
                if m and m.value:
                    with USERS_LOCK:
                        s = SESSIONS.get(m.value)
                        if s and s["exp"] > time.time():
                            return s["user"], s["role"]
                        if s:
                            SESSIONS.pop(m.value, None)
            except Exception:
                pass
        hdr = self.headers.get("Authorization")
        if hdr and hdr.startswith("Basic "):
            try:
                dec = base64.b64decode(hdr[6:].strip(), validate=True).decode("utf-8")
                if ":" in dec:
                    u, pw = dec.split(":", 1)
                    eu, ep = web_auth_config()
                    if ep and hmac.compare_digest(u.encode(), eu.encode()) and hmac.compare_digest(pw.encode(), ep.encode()):
                        return eu, "admin"
                    with USERS_LOCK:
                        rec = load_users().get(u)
                    if rec and verify_password(pw, rec.get("hash", "")):
                        return u, rec.get("role", "mod")
            except (ValueError, UnicodeDecodeError):
                pass
        return None, None

    def _cookie_header(self, token: str, max_age: int) -> str:
        parts = [f"dt_session={token}", "Path=/", "HttpOnly", "SameSite=Lax", f"Max-Age={max_age}"]
        if self.headers.get("X-Forwarded-Proto", "").lower() == "https":
            parts.append("Secure")
        return "; ".join(parts)

    def _require_admin(self) -> None:
        if self._role != "admin":
            raise HttpError(403, "admin role required")

    def _route(self):
        url = urllib.parse.urlsplit(self.path)
        q = {k: v[-1] for k, v in urllib.parse.parse_qs(url.query).items()}
        auth_user, auth_pass = web_auth_config()
        users_exist = has_users()
        self._user, self._role = None, None

        # Legacy DT_WEB_PASS-only mode (no dtusers.json): preserve exact HTTP Basic Auth behavior.
        if auth_pass and not users_exist:
            if not check_basic_auth(self.headers.get("Authorization"), auth_user, auth_pass):
                self._send(
                    401,
                    b'{"error":"authentication required"}',
                    "application/json",
                    {"WWW-Authenticate": 'Basic realm="Dirt Town Server Manager", charset="UTF-8"'},
                )
                return
            self._user, self._role = auth_user, "admin"
        elif users_exist:
            public_get = self.command in ("GET", "HEAD") and (
                url.path in STATIC_FILES or url.path.startswith("/fonts/") or url.path == "/api/auth/me"
            )
            public_post = self.command == "POST" and url.path in ("/api/auth/login", "/api/auth/logout")
            if not (public_get or public_post):
                u, role = self._session_user()
                if not u:
                    self._json({"error": "authentication required"}, 401)
                    return
                self._user, self._role = u, role
                if url.path in ADMIN_ONLY_PATHS and role != "admin":
                    self._json({"error": "admin role required"}, 403)
                    return
        else:
            # First-run setup mode (no dtusers.json and no DT_WEB_PASS):
            # Lock all API endpoints until an admin is created locally on the server.
            public_get = self.command in ("GET", "HEAD") and (
                url.path in STATIC_FILES or url.path.startswith("/fonts/") or url.path == "/api/auth/me"
            )
            public_post = self.command == "POST" and url.path == "/api/auth/setup"
            if not (public_get or public_post):
                self._json({"error": "initial admin setup required"}, 403)
                return
            self._user, self._role = None, None

        try:
            if self.command in ("GET", "HEAD"):
                if url.path in STATIC_FILES:
                    name, ctype = STATIC_FILES[url.path]
                    with open(os.path.join(STATIC, name), "rb") as f:
                        return self._send(200, f.read(), ctype)
                if url.path.startswith("/fonts/"):
                    data = dtassets.game_font(GAME, url.path[len("/fonts/"):])
                    if data is None:
                        raise HttpError(404, "no such font")
                    return self._send(200, data, "font/ttf", {"Cache-Control": "public, max-age=86400"})
                fn = getattr(self, "get_" + url.path.strip("/").replace("/", "_").replace("-", "_"), None)
                if not url.path.startswith("/api/") or fn is None:
                    raise HttpError(404, "not found")
                return fn(q)
            if self.command == "POST":
                # Pages on other sites cannot send this header without the browser asking first,
                # which this server never allows.
                if self.headers.get("X-DT") != "1":
                    raise HttpError(403, "missing X-DT header")
                fn = getattr(self, "post_" + url.path.strip("/").replace("/", "_").replace("-", "_"), None)
                if not url.path.startswith("/api/") or fn is None:
                    raise HttpError(404, "not found")
                return fn(q)
            raise HttpError(405, "method not allowed")
        except HttpError as e:
            self._json({"error": str(e)}, e.code)
        except Busy as e:
            self._json({"error": str(e)}, 409)
        except ConsoleError as e:
            self._json({"error": str(e)}, 503)
        except (OSError, ValueError) as e:
            self._json({"error": str(e)}, 400)

    do_GET = do_HEAD = do_POST = _route

    # -- state
    def get_api_state(self, q):
        cfg = load_config()
        with SUP.lock:
            proc = {"state": SUP.state, "pid": SUP.proc.pid if SUP.proc else None, "started_at": SUP.started_at,
                    "last_exit": SUP.last_exit, "restarts": SUP.restarts, "want_running": SUP.want_running,
                    "auto_restart": SUP.auto_restart, "next_start_at": SUP.next_start_at, "job": SUP.job,
                    "last_job": SUP.last_job, "pending_game_settings": sorted(SUP.pending_game_settings)}
            server, err = SUP.status, SUP.status_error
        self._json({"now": time.time(), "version": VERSION, "process": proc, "usage": SUP.usage, "server": server,
                    "console_error": err, "metrics": game_metrics(cfg),
                    "map_port": int(os.environ.get("DT_MAP_PORT", "8090")) if env_flag("DT_MAP", True) else 0,
                    "map_url": os.environ.get("DT_MAP_URL", "").strip(),
                    "config": {"name": cfg_get(cfg, "server.name"), "public_ip": cfg_get(cfg, "server.public_ip"),
                               "game_port": cfg_get(cfg, "server.game_port"), "site": cfg_get(cfg, "host.site"),
                               "site_label": site_display_name(cfg_get(cfg, "host.site")),
                               "save": cfg_get(cfg, "host.save")}})

    def post_api_server(self, q):
        b = self._json_body()
        action = b.get("action")
        seconds = max(0, min(int(b.get("seconds", 10)), 600))
        reason = str(b.get("reason") or "the server is restarting")[:200]
        if action == "start":
            SUP.run_job("starting the server", SUP.start)
        elif action == "stop":
            SUP.run_job("stopping the server", lambda: SUP.stop(seconds, reason))
        elif action == "restart":
            SUP.run_job("restarting the server", lambda: (SUP.stop(seconds, reason), SUP.start()))
        elif action == "kill":
            self._require_admin()
            SUP.kill()
        elif action == "auto_restart":
            self._require_admin()
            SUP.auto_restart = bool(b.get("on"))
        else:
            raise HttpError(400, "action: start, stop, restart, kill or auto_restart")
        self._json({"ok": True})

    def post_api_console(self, q):
        line = str(self._json_body().get("line", "")).strip()
        if not line:
            raise HttpError(400, "empty command")
        if self._role != "admin" and line.split()[0].lower() not in MOD_CONSOLE_CMDS:
            raise HttpError(403, "command requires admin role")
        if not SUP.running():
            raise HttpError(409, "the server is not running")
        self._json({"reply": console_call(*SUP.console_cfg, line)})

    # -- settings
    def get_api_settings(self, q):
        cfg = load_config()
        values, present = {}, []
        for k in SCHEMA:
            v = cfg.get(k["section"], {}).get(k["key"])
            if v is not None:
                present.append(k["id"])
            v = k["default"] if v is None else v
            values[k["id"]] = ("********" if v else "") if k["kind"] == "secret" else v
        gs = read_game_settings(cfg)
        game = [{"key": key, "kind": game_kind(v), "value": v, "help": GAME_SETTING_HELP.get(key, ""),
                 "managed": key in LOW_SETTINGS_KEYS and bool(cfg_get(cfg, "render.low_settings"))
                 and bool(cfg_get(cfg, "render.offscreen")), "player_side": key in PLAYER_SIDE}
                for key, v in gs.items() if not isinstance(v, (dict, list))]
        self._json({"schema": SCHEMA, "sections": SECTIONS, "values": values, "present": present,
                    "game": {"path": game_settings_path(cfg), "values": game,
                             "pending": SUP.pending_game_settings}})

    def post_api_settings(self, q):
        changes = self._json_body().get("values", {})
        if not isinstance(changes, dict) or not changes:
            raise HttpError(400, "nothing to change")
        text = read_text(CONFIG) if os.path.exists(CONFIG) else ""
        ed = TomlEditor(text)
        clean = {}
        for key_id, v in changes.items():
            k = SCHEMA_BY_ID.get(key_id)
            if not k:
                raise HttpError(400, f"unknown setting {key_id}")
            if k["kind"] == "secret" and v == "********":
                continue
            v = coerce(k, v)
            clean[key_id] = v
            ed.set(k["section"], k["key"], toml_value(k["kind"], v))
        try:
            tomllib.loads(ed.text())
        except tomllib.TOMLDecodeError as e:
            raise HttpError(400, f"the result would not be valid TOML: {e}") from None
        write_atomic(CONFIG, ed.text(), keep_previous=True)
        log(f"dtserver.toml changed: {', '.join(sorted(clean))}")
        live, restart = [], []
        for key_id, v in clean.items():
            k = SCHEMA_BY_ID[key_id]
            if k["live"] and SUP.running():
                cmd = {"motd": lambda: f"motd {v}" if v else None, "cap": lambda: f"cap {v}",
                       "hide": lambda: f"hide {'on' if v else 'off'}",
                       "map": lambda: f"map {'on' if v else 'off'}"}[k["live"]]()
                if cmd:
                    try:
                        live.append({"id": key_id, "reply": console_call(*SUP.console_cfg, cmd)})
                        continue
                    except ConsoleError as e:
                        live.append({"id": key_id, "reply": str(e)})
            if SUP.running():
                restart.append(key_id)
        self._json({"ok": True, "live": live, "restart": restart})

    def post_api_game_settings(self, q):
        changes = self._json_body().get("values", {})
        cfg = load_config()
        current = read_game_settings(cfg)
        clean = {}
        for key, v in changes.items():
            if not re.fullmatch(r"[A-Za-z0-9_]+", key):
                raise HttpError(400, f"bad key {key}")
            kind = game_kind(current[key]) if key in current else game_kind(v)
            clean[key] = coerce({"kind": kind, "label": key, "min": None, "max": None}, v)
        write_game_settings(cfg, clean)
        if SUP.running():
            SUP.pending_game_settings.update(clean)  # written again before the next start
        self._json({"ok": True, "restart": SUP.running()})

    # -- level
    def get_api_levels(self, q):
        cfg = load_config()
        home = data_home(cfg)
        saves = list_dir(os.path.join(home, "saves")) if home else []
        sites = [{"id": s, "label": label, "kind": "built-in"} for s, label in BUILTIN_SITES]
        known = {s["id"] for s in sites}
        if home:
            for s in find_user_sites(home):
                if s["id"] not in known:
                    sites.append(s)
                    known.add(s["id"])
        for sv in saves:
            if sv["site"] not in known:
                sites.append({"id": sv["site"], "label": sv["site"], "kind": "from a save"})
                known.add(sv["site"])
        self._json({"sites": sites, "saves": saves, "site": cfg_get(cfg, "host.site"),
                    "save": cfg_get(cfg, "host.save"), "data_home": home})

    def post_api_level(self, q):
        b = self._json_body()
        site = str(b.get("site", "")).strip()
        if os.name == "nt" and re.match(r"^[Zz]:[A-Za-z]:[\\/]", site):
            site = site[2:]
        save = str(b.get("save", "")).strip()
        if "\n" in site or "\n" in save or len(site) > 400 or len(save) > 400:
            raise HttpError(400, "bad site or save")
        if save not in ("", "latest", "new") and "/" not in save and "\\" not in save and not SAVE_NAME.match(
                save if save.endswith(".save") else save + ".save"):
            raise HttpError(400, "bad save name")
        seconds = max(0, min(int(b.get("seconds", 10)), 600))
        restart = bool(b.get("restart", True))
        with SUP.lock:
            if SUP.job:
                raise Busy(f"busy: {SUP.job}")
        # Written at once, so the page shows the new choice straight away. The game reads it only
        # as it starts, so the running one is not affected until the restart below.
        ed = TomlEditor(read_text(CONFIG))
        ed.set("host", "site", toml_str(site))
        ed.set("host", "save", toml_str("" if save == "latest" else save))
        tomllib.loads(ed.text())
        write_atomic(CONFIG, ed.text(), keep_previous=True)
        log(f"[host] site = {site!r}, save = {save or 'latest'!r}")
        if restart:
            SUP.with_server_stopped(f"switching to {site_display_name(site) or 'the menu'}", lambda: None, True, seconds,
                                    str(b.get("reason") or "the server is changing site"))
        self._json({"ok": True})

    # -- saves
    def _home(self) -> str:
        home = data_home(load_config())
        if not home:
            raise HttpError(409, "public_ip is not an IPv4 address, so the game's data folder is unknown")
        return home

    @staticmethod
    def _name(name: str) -> str:
        if not SAVE_NAME.match(name or "") or "/" in name or "\\" in name or ".." in name:
            raise HttpError(400, "bad file name")
        return name

    def get_api_saves(self, q):
        home = self._home()
        self._json({"saves": list_dir(os.path.join(home, "saves")), "backups": list_dir(os.path.join(home, "backup")),
                    "data_home": home})

    def get_api_saves_file(self, q):
        folder = {"saves": "saves", "backup": "backup"}.get(q.get("kind", "saves"))
        if not folder:
            raise HttpError(400, "kind: saves or backup")
        path = os.path.join(self._home(), folder, self._name(q.get("name", "")))
        if not os.path.isfile(path):
            raise HttpError(404, "no such file")
        size = os.path.getsize(path)
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(size))
        self.send_header("Content-Disposition", f"attachment; filename=\"{os.path.basename(path)}\"")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        with open(path, "rb") as f:
            shutil.copyfileobj(f, self.wfile)

    def post_api_saves_upload(self, q):
        home = self._home()
        name = self._name(q.get("name", ""))
        n = int(self.headers.get("Content-Length") or 0)
        if n <= 0 or n > 512 << 20:
            raise HttpError(413, "a save must be 1 byte to 512 MB")
        os.makedirs(os.path.join(home, "saves"), exist_ok=True)
        tmp = os.path.join(home, "saves", f".upload-{secrets.token_hex(6)}")
        left = n
        with open(tmp, "wb") as f:
            while left:
                chunk = self.rfile.read(min(left, 1 << 20))
                if not chunk:
                    break
                f.write(chunk)
                left -= len(chunk)
        if left:
            os.remove(tmp)
            raise HttpError(400, "the upload was cut short")

        def op():
            moved = move_to_backup(home, name)
            os.replace(tmp, os.path.join(home, "saves", name))
            log(f"save uploaded: {name}" + (f" (the old one is now backup/{moved})" if moved else ""))

        restart = q.get("restart") == "1"
        try:
            SUP.with_server_stopped(f"putting {name} in place", op, restart, int(q.get("seconds", 10)),
                                    "the server is loading a different save")
        except Busy:
            os.remove(tmp)
            raise
        self._json({"ok": True})

    def post_api_saves_remove(self, q):
        b = self._json_body()
        home = self._home()
        name = self._name(str(b.get("name", "")))
        kind = b.get("kind", "saves")
        if kind == "saves":
            def op():
                moved = move_to_backup(home, name)
                log(f"save {name} moved to backup/{moved}")
        elif kind == "backup":
            def op():
                os.remove(os.path.join(home, "backup", name))
                log(f"backup {name} deleted")
        else:
            raise HttpError(400, "kind: saves or backup")
        SUP.with_server_stopped(f"removing {name}", op, bool(b.get("restart")), int(b.get("seconds", 10)),
                                "the server is restarting")
        self._json({"ok": True})

    def post_api_saves_restore(self, q):
        b = self._json_body()
        home = self._home()
        name = self._name(str(b.get("name", "")))
        target = BACKUP_STAMP.sub("", name)
        src = os.path.join(home, "backup", name)
        if not os.path.isfile(src):
            raise HttpError(404, "no such backup")

        def op():
            moved = move_to_backup(home, target)
            os.makedirs(os.path.join(home, "saves"), exist_ok=True)
            shutil.copy2(src, os.path.join(home, "saves", target))
            log(f"backup {name} restored as {target}" + (f"; the old one is backup/{moved}" if moved else ""))

        SUP.with_server_stopped(f"restoring {name}", op, bool(b.get("restart", True)), int(b.get("seconds", 10)),
                                "the server is restoring a save")
        self._json({"ok": True, "as": target})

    # -- helper settings (t26-helper.toml: Discord webhook & backups)
    @staticmethod
    def _helper_path() -> str:
        return os.path.join(GAME, "t26-helper.toml")

    def get_api_helper_settings(self, q):
        self._require_admin()
        p = self._helper_path()
        cfg = {
            "discord_webhook_url": "",
            "server_label": "Dirt Town Root Server",
            "backup_enabled": True,
            "backup_interval_min": 30,
            "backup_keep": 24,
            "log_file": "dtserver.log",
            "data_dir": "serverdata",
            "backup_dir": "backups",
        }
        if os.path.isfile(p):
            try:
                with open(p, "rb") as f:
                    d = tomllib.load(f)
                for k in cfg:
                    if k in d:
                        cfg[k] = d[k]
            except Exception:
                pass
        self._json({
            "path": p,
            "exists": os.path.isfile(p),
            "webhook_set": bool(str(cfg["discord_webhook_url"]).strip()),
            "values": {
                "server_label": str(cfg["server_label"]),
                "backup_enabled": bool(cfg["backup_enabled"]),
                "backup_interval_min": int(cfg["backup_interval_min"]),
                "backup_keep": int(cfg["backup_keep"]),
            },
        })

    def post_api_helper_settings(self, q):
        self._require_admin()
        b = self._json_body()
        p = self._helper_path()
        cfg = {
            "discord_webhook_url": "",
            "server_label": "Dirt Town Root Server",
            "backup_enabled": True,
            "backup_interval_min": 30,
            "backup_keep": 24,
            "log_file": "dtserver.log",
            "data_dir": "serverdata",
            "backup_dir": "backups",
        }
        if os.path.isfile(p):
            try:
                with open(p, "rb") as f:
                    d = tomllib.load(f)
                for k in cfg:
                    if k in d:
                        cfg[k] = d[k]
            except Exception:
                pass
        if b.get("clear_webhook"):
            cfg["discord_webhook_url"] = ""
        elif "discord_webhook_url" in b and str(b["discord_webhook_url"]).strip() != "":
            url = str(b["discord_webhook_url"]).strip()
            if not (url.startswith("https://discord.com/api/webhooks/") or url.startswith("https://discordapp.com/api/webhooks/")):
                raise HttpError(400, "webhook URL must start with https://discord.com/api/webhooks/")
            cfg["discord_webhook_url"] = url
        if "server_label" in b:
            cfg["server_label"] = str(b["server_label"]).strip()[:120] or "Dirt Town Root Server"
        if "backup_enabled" in b:
            cfg["backup_enabled"] = bool(b["backup_enabled"])
        if "backup_interval_min" in b:
            cfg["backup_interval_min"] = max(5, min(1440, int(b["backup_interval_min"])))
        if "backup_keep" in b:
            cfg["backup_keep"] = max(1, min(200, int(b["backup_keep"])))

        def qstr(s: str) -> str:
            return '"' + str(s).replace("\\", "\\\\").replace('"', '\\"') + '"'

        lines = [
            "# T26 Dirt Town Dedicated Server Helper (Auto-Backup + Discord Webhook)",
            "# WICHTIG: Niemals mit echter Webhook-URL in Git committen!",
            "",
            f"discord_webhook_url = {qstr(cfg['discord_webhook_url'])}",
            f"server_label = {qstr(cfg['server_label'])}",
            "",
            f"backup_enabled = {'true' if cfg['backup_enabled'] else 'false'}",
            f"backup_interval_min = {cfg['backup_interval_min']}",
            f"backup_keep = {cfg['backup_keep']}",
            "",
            f"log_file = {qstr(cfg['log_file'])}",
            f"data_dir = {qstr(cfg['data_dir'])}",
            f"backup_dir = {qstr(cfg['backup_dir'])}",
            "",
        ]
        tmp = p + ".tmp"
        with open(tmp, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(lines))
        os.replace(tmp, p)
        log("t26-helper.toml updated")
        self._json({"ok": True, "webhook_set": bool(cfg["discord_webhook_url"])})

    # -- mods
    @staticmethod
    def _mod_info(folder: str, path: str, enabled: bool) -> dict:
        info = {"folder": folder, "id": folder, "name": folder, "author": "", "version": "",
                "items": 0, "size": 0, "enabled": enabled, "workshop": folder.isdigit(), "valid": False}
        toml_path = os.path.join(path, "mod.toml")
        if os.path.isfile(toml_path):
            try:
                with open(toml_path, "rb") as f:
                    d = tomllib.load(f)
                info["valid"] = True
                info["id"] = str(d.get("id") or folder)
                info["name"] = str(d.get("name") or folder)
                info["author"] = str(d.get("author") or "")
                if d.get("version") is not None:
                    info["version"] = str(d.get("version"))
                items = d.get("item")
                if isinstance(items, list):
                    info["items"] = len(items)
            except Exception:
                pass
        total = 0
        for root, _, files in os.walk(path):
            for fn in files:
                try:
                    total += os.path.getsize(os.path.join(root, fn))
                except OSError:
                    pass
        info["size"] = total
        return info

    def get_api_mods(self, q):
        home = self._home()
        mods = []
        for sub, enabled in (("mods", True), ("mods_disabled", False)):
            base = os.path.join(home, sub)
            if not os.path.isdir(base):
                continue
            for entry in sorted(os.listdir(base)):
                full = os.path.join(base, entry)
                if os.path.isdir(full) and os.path.isfile(os.path.join(full, "mod.toml")):
                    mods.append(self._mod_info(entry, full, enabled))
        mods.sort(key=lambda m: (not m["enabled"], m["name"].lower(), m["folder"].lower()))
        self._json({"path": os.path.join(home, "mods"), "mods": mods})

    def post_api_mods(self, q):
        b = self._json_body()
        home = self._home()
        action = str(b.get("action", ""))
        folder = str(b.get("folder", "")).strip()
        if action in ("toggle", "delete"):
            if not folder or folder in (".", "..") or not re.match(r"^[A-Za-z0-9._-]+$", folder):
                raise HttpError(400, "invalid mod folder")
        restart = bool(b.get("restart", False))
        seconds = max(0, min(int(b.get("seconds", 10)), 600))
        active_dir = os.path.join(home, "mods")
        disabled_dir = os.path.join(home, "mods_disabled")

        if action == "toggle":
            enable = bool(b.get("enabled"))
            src = os.path.join(disabled_dir if enable else active_dir, folder)
            dst_dir = active_dir if enable else disabled_dir
            dst = os.path.join(dst_dir, folder)
            if not os.path.isdir(src):
                raise HttpError(404, "mod not found")
            if os.path.exists(dst):
                raise HttpError(409, "target mod folder already exists")

            def op():
                os.makedirs(dst_dir, exist_ok=True)
                shutil.move(src, dst)
                log(f"mod {folder} {'enabled' if enable else 'disabled'}")

            title = f"{'enabling' if enable else 'disabling'} mod {folder}"
        elif action == "delete":
            src = os.path.join(active_dir, folder)
            if not os.path.isdir(src):
                src = os.path.join(disabled_dir, folder)
            if not os.path.isdir(src):
                raise HttpError(404, "mod not found")

            def op():
                shutil.rmtree(src)
                log(f"mod {folder} deleted")

            title = f"deleting mod {folder}"
        elif action == "bulk_toggle":
            enable = bool(b.get("enabled"))
            folders = [str(x).strip() for x in (b.get("folders") or []) if str(x).strip()]
            if not folders:
                raise HttpError(400, "no mods selected")
            for fn in folders:
                if fn in (".", "..") or not re.match(r"^[A-Za-z0-9._-]+$", fn):
                    raise HttpError(400, f"invalid mod folder: {fn}")
            src_dir = disabled_dir if enable else active_dir
            dst_dir = active_dir if enable else disabled_dir

            def op():
                os.makedirs(dst_dir, exist_ok=True)
                moved = 0
                for fn in folders:
                    src = os.path.join(src_dir, fn)
                    dst = os.path.join(dst_dir, fn)
                    if os.path.isdir(src) and not os.path.exists(dst):
                        shutil.move(src, dst)
                        moved += 1
                log(f"bulk mod {'enable' if enable else 'disable'}: {moved} mod(s)")

            title = f"{'enabling' if enable else 'disabling'} {len(folders)} mod(s)"
        elif action == "bulk_delete":
            folders = [str(x).strip() for x in (b.get("folders") or []) if str(x).strip()]
            if not folders:
                raise HttpError(400, "no mods selected")
            for fn in folders:
                if fn in (".", "..") or not re.match(r"^[A-Za-z0-9._-]+$", fn):
                    raise HttpError(400, f"invalid mod folder: {fn}")

            def op():
                deleted = 0
                for fn in folders:
                    for base in (active_dir, disabled_dir):
                        p = os.path.join(base, fn)
                        if os.path.isdir(p):
                            shutil.rmtree(p)
                            deleted += 1
                log(f"bulk mod delete: {deleted} mod(s)")

            title = f"deleting {len(folders)} mod(s)"
        else:
            raise HttpError(400, "action: toggle, delete, bulk_toggle or bulk_delete")

        if restart and SUP.running():
            SUP.with_server_stopped(title, op, True, seconds, "the server is updating mods")
        else:
            op()
        self._json({"ok": True, "restarted": bool(restart and SUP.running())})

    def post_api_mods_upload(self, q):
        self._require_admin()
        home = self._home()
        raw_name = os.path.basename(str(q.get("name", "mod.zip")))
        if not raw_name.lower().endswith(".zip"):
            raise HttpError(400, "only .zip files are supported")
        max_zip = 256 << 20
        left = int(self.headers.get("Content-Length") or 0)
        if left <= 0 or left > max_zip:
            raise HttpError(413, "zip must be between 1 B and 256 MB")
        tmp_dir = tempfile.mkdtemp(prefix="dtmod_", dir=home if os.path.isdir(home) else None)
        tmp_zip = os.path.join(tmp_dir, "upload.zip")
        try:
            with open(tmp_zip, "wb") as f:
                rem = left
                while rem:
                    chunk = self.rfile.read(min(rem, 1 << 20))
                    if not chunk:
                        break
                    f.write(chunk)
                    rem -= len(chunk)
            if rem:
                raise HttpError(400, "upload was cut short")
            try:
                zf = zipfile.ZipFile(tmp_zip, "r")
            except zipfile.BadZipFile:
                raise HttpError(400, "invalid zip file") from None
            with zf:
                infos = zf.infolist()
                total_uncomp = sum(i.file_size for i in infos)
                if total_uncomp > (512 << 20):
                    raise HttpError(413, "uncompressed mod exceeds 512 MB")
                norm_files = []
                for info in infos:
                    if info.is_dir():
                        continue
                    rel = info.filename.replace("\\", "/").lstrip("/")
                    parts = [p for p in rel.split("/") if p and p != "."]
                    if not parts or ".." in parts:
                        raise HttpError(400, f"unsafe path in zip: {info.filename}")
                    norm_files.append((info, parts))
                toml_hits = [parts for _, parts in norm_files if parts[-1] == "mod.toml" and len(parts) in (1, 2)]
                if len(toml_hits) != 1:
                    raise HttpError(400, "zip must contain exactly one mod.toml (at root or inside one folder)")
                strip_prefix = toml_hits[0][0] if len(toml_hits[0]) == 2 else None
                if strip_prefix and any(parts[0] != strip_prefix for _, parts in norm_files):
                    raise HttpError(400, "zip contains files outside the mod folder")
                stage = os.path.join(tmp_dir, "stage")
                os.makedirs(stage, exist_ok=True)
                for info, parts in norm_files:
                    sub = parts[1:] if strip_prefix else parts
                    if not sub:
                        continue
                    dst_file = os.path.join(stage, *sub)
                    os.makedirs(os.path.dirname(dst_file), exist_ok=True)
                    with zf.open(info, "r") as src_f, open(dst_file, "wb") as out_f:
                        shutil.copyfileobj(src_f, out_f, 1 << 20)
            toml_path = os.path.join(stage, "mod.toml")
            try:
                with open(toml_path, "rb") as f:
                    meta = tomllib.load(f)
            except Exception as e:
                raise HttpError(400, f"invalid mod.toml: {e}") from None
            folder = str(meta.get("id") or strip_prefix or os.path.splitext(raw_name)[0]).strip()
            folder = re.sub(r"[^A-Za-z0-9._-]", "_", folder)
            if not folder or folder in (".", ".."):
                raise HttpError(400, "invalid mod id / folder name")
            target = os.path.join(home, "mods", folder)
            restart = q.get("restart") == "1"
            seconds = max(0, min(int(q.get("seconds", 10)), 600))

            def op():
                try:
                    os.makedirs(os.path.join(home, "mods"), exist_ok=True)
                    if os.path.isdir(target):
                        shutil.rmtree(target)
                    stale_disabled = os.path.join(home, "mods_disabled", folder)
                    if os.path.isdir(stale_disabled):
                        shutil.rmtree(stale_disabled)
                    shutil.move(stage, target)
                    log(f"mod uploaded: {folder} ({raw_name})")
                finally:
                    shutil.rmtree(tmp_dir, ignore_errors=True)

            if restart and SUP.running():
                SUP.with_server_stopped(f"installing mod {folder}", op, True, seconds, "the server is updating mods")
            else:
                op()
            self._json({"ok": True, "folder": folder, "name": str(meta.get("name") or folder)})
        except Exception:
            shutil.rmtree(tmp_dir, ignore_errors=True)
            raise

    # -- auth & users
    def _is_local(self) -> bool:
        return self._client_ip() in ("127.0.0.1", "::1")

    def get_api_auth_me(self, q):
        users_exist = has_users()
        _, auth_pass = web_auth_config()
        u, role = self._session_user() if users_exist else (self._user, self._role)
        needs_setup = (not users_exist) and (not auth_pass)
        self._json({
            "auth_required": bool(users_exist or auth_pass),
            "needs_setup": needs_setup,
            "is_local": self._is_local() or env_flag("DT_ALLOW_REMOTE_SETUP", False),
            "has_users": users_exist,
            "user": u,
            "role": role if u else None,
        })

    def post_api_auth_setup(self, q):
        _, auth_pass = web_auth_config()
        if has_users() or auth_pass:
            raise HttpError(409, "setup already completed")
        if not (self._is_local() or env_flag("DT_ALLOW_REMOTE_SETUP", False)):
            raise HttpError(403, "initial setup is only allowed locally on the server (127.0.0.1)")
        b = self._json_body()
        username = str(b.get("username", "")).strip()
        password = str(b.get("password", ""))
        password2 = str(b.get("password2", password))
        if not re.match(r"^[A-Za-z0-9_.-]{2,32}$", username):
            raise HttpError(400, "username must be 2-32 chars (letters, digits, _ . -)")
        if len(password) < 8:
            raise HttpError(400, "password must be at least 8 characters")
        if password != password2:
            raise HttpError(400, "passwords do not match")
        with USERS_LOCK:
            if load_users():
                raise HttpError(409, "setup already completed")
            save_users({username: {"hash": hash_password(password), "role": "admin", "created": int(time.time())}})
            tok = secrets.token_urlsafe(32)
            SESSIONS[tok] = {"user": username, "role": "admin", "exp": time.time() + SESSION_TTL_S}
        log(f"initial admin created locally: {username}")
        self._json({"ok": True, "user": username, "role": "admin"}, 200,
                   {"Set-Cookie": self._cookie_header(tok, SESSION_TTL_S)})

    def post_api_auth_login(self, q):
        ip = self._client_ip()
        retry = rate_check(ip)
        if retry:
            self._json({"error": f"too many failed logins; try again in {retry} s", "retry_after": retry},
                       429, {"Retry-After": str(retry)})
            return
        b = self._json_body()
        # Hidden honeypot field: bots fill it, humans never see it.
        if str(b.get("website", "")).strip():
            rate_fail(ip)
            time.sleep(0.4)
            raise HttpError(401, "invalid credentials")
        username = str(b.get("username", "")).strip()
        password = str(b.get("password", ""))
        ok_role = None
        eu, ep = web_auth_config()
        if ep and hmac.compare_digest(username.encode(), eu.encode()) and hmac.compare_digest(password.encode(), ep.encode()):
            ok_role = "admin"
        else:
            with USERS_LOCK:
                rec = load_users().get(username)
            if rec and verify_password(password, rec.get("hash", "")):
                ok_role = rec.get("role", "mod")
        if not ok_role:
            rate_fail(ip)
            time.sleep(0.4)
            raise HttpError(401, "invalid credentials")
        rate_clear(ip)
        tok = secrets.token_urlsafe(32)
        with USERS_LOCK:
            now = time.time()
            for k in [k for k, v in SESSIONS.items() if v["exp"] <= now]:
                SESSIONS.pop(k, None)
            SESSIONS[tok] = {"user": username, "role": ok_role, "exp": now + SESSION_TTL_S}
        log(f"web login: {username} ({ok_role}) from {ip}")
        self._json({"ok": True, "user": username, "role": ok_role}, 200,
                   {"Set-Cookie": self._cookie_header(tok, SESSION_TTL_S)})

    def post_api_auth_logout(self, q):
        raw_cookie = self.headers.get("Cookie", "")
        if raw_cookie:
            jar = http_cookies.SimpleCookie()
            try:
                jar.load(raw_cookie)
                m = jar.get("dt_session")
                if m and m.value:
                    with USERS_LOCK:
                        SESSIONS.pop(m.value, None)
            except Exception:
                pass
        self._json({"ok": True}, 200, {"Set-Cookie": self._cookie_header("", 0)})

    def get_api_users(self, q):
        self._require_admin()
        with USERS_LOCK:
            users = load_users()
        out = [{"username": k, "role": v.get("role", "mod"), "created": v.get("created", 0)}
               for k, v in sorted(users.items(), key=lambda kv: kv[0].lower())]
        self._json({"users": out, "path": users_path()})

    def post_api_users(self, q):
        self._require_admin()
        b = self._json_body()
        action = str(b.get("action", ""))
        username = str(b.get("username", "")).strip()
        if not re.match(r"^[A-Za-z0-9_.-]{2,32}$", username):
            raise HttpError(400, "username must be 2-32 chars (letters, digits, _ . -)")
        with USERS_LOCK:
            users = load_users()
            if action == "add":
                if username in users:
                    raise HttpError(409, "user already exists")
                password = str(b.get("password", ""))
                if len(password) < 8:
                    raise HttpError(400, "password must be at least 8 characters")
                role = str(b.get("role", "mod"))
                if role not in VALID_ROLES:
                    raise HttpError(400, "role: admin or mod")
                if not users:
                    role = "admin"  # first user is always admin
                users[username] = {"hash": hash_password(password), "role": role, "created": int(time.time())}
                save_users(users)
                log(f"web user added: {username} ({role})")
            elif action == "passwd":
                if username not in users:
                    raise HttpError(404, "user not found")
                password = str(b.get("password", ""))
                if len(password) < 8:
                    raise HttpError(400, "password must be at least 8 characters")
                users[username]["hash"] = hash_password(password)
                save_users(users)
                log(f"web user password changed: {username}")
            elif action == "role":
                if username not in users:
                    raise HttpError(404, "user not found")
                role = str(b.get("role", ""))
                if role not in VALID_ROLES:
                    raise HttpError(400, "role: admin or mod")
                if users[username].get("role") == "admin" and role != "admin":
                    admins = sum(1 for v in users.values() if v.get("role") == "admin")
                    if admins <= 1:
                        raise HttpError(400, "cannot demote the last admin")
                users[username]["role"] = role
                save_users(users)
                for s in SESSIONS.values():
                    if s["user"] == username:
                        s["role"] = role
                log(f"web user role changed: {username} -> {role}")
            elif action == "delete":
                if username not in users:
                    raise HttpError(404, "user not found")
                if username == self._user:
                    raise HttpError(400, "cannot delete your own account")
                if users[username].get("role") == "admin":
                    admins = sum(1 for v in users.values() if v.get("role") == "admin")
                    if admins <= 1:
                        raise HttpError(400, "cannot delete the last admin")
                users.pop(username)
                save_users(users)
                for k in [k for k, v in SESSIONS.items() if v["user"] == username]:
                    SESSIONS.pop(k, None)
                log(f"web user deleted: {username}")
            else:
                raise HttpError(400, "action: add, passwd, role or delete")
        self._json({"ok": True})

    # -- bans
    def get_api_bans(self, q):
        if SUP.running():
            try:
                reply = console_call(*SUP.console_cfg, "bans")
                lines = [] if reply.startswith("the ban list is empty") else reply.splitlines()
                return self._json({"source": "console", "lines": lines})
            except ConsoleError:
                pass
        try:
            lines = [l.strip() for l in read_text(ban_path(load_config())).splitlines() if l.strip()]
        except FileNotFoundError:
            lines = []
        self._json({"source": "file", "lines": lines})

    def post_api_bans(self, q):
        b = self._json_body()
        entry = str(b.get("entry", "")).strip()
        note = str(b.get("note", "")).replace("\n", " ").replace("#", "")[:200].strip()
        add = b.get("action") == "add"
        if SUP.running():
            reply = console_call(*SUP.console_cfg, f"ban {entry} {note}" if add else f"unban {entry}")
            return self._json({"reply": reply})
        if not valid_ban_entry(entry):
            raise HttpError(400, "a ban is a SteamID64 (17 digits), an IPv4 address, or an IPv4 CIDR")
        path = ban_path(load_config())
        lines = read_text(path).splitlines() if os.path.exists(path) else []
        keep = [l for l in lines if l.split("#", 1)[0].strip() != entry]
        if add:
            keep.append(f"{entry}  # {note}" if note else entry)
        elif len(keep) == len(lines):
            raise HttpError(404, "not in the ban list")
        write_atomic(path, "\n".join(keep) + "\n")
        self._json({"reply": ("banned " if add else "unbanned ") + entry})

    # -- logs
    def get_api_log(self, q):
        n = max(10, min(int(q.get("lines", 300)), 5000))
        src = q.get("source", "server")
        cfg = load_config()
        if src == "server":
            path = windows_to_unix(cfg_get(cfg, "server.log_file"))
            lines = tail(path, n)
        elif src == "game":
            path = newest_game_log(cfg)
            lines = tail(path, n) if path else []
        elif src == "output":
            path = None
            lines = list(SUP.output)[-n:]
        else:
            raise HttpError(400, "source: server, game or output")
        self._json({"path": path, "lines": lines})


def coerce(k: dict, v):
    kind = k["kind"]
    try:
        if kind == "bool":
            if isinstance(v, str):
                v = v.lower() in ("1", "true", "yes", "on")
            return bool(v)
        if kind in ("int", "float"):
            if isinstance(v, bool):
                raise ValueError
            v = int(v) if kind == "int" else float(v)
            if v != v or k.get("min") is not None and v < k["min"] or k.get("max") is not None and v > k["max"]:
                raise HttpError(400, f"{k['label']}: {k['min']}..{k['max']}")
            return v
        if kind == "list":
            if isinstance(v, str):
                v = [s.strip() for s in v.splitlines()]
            return [str(s) for s in v if str(s).strip()]
        return str(v)
    except (TypeError, ValueError):
        raise HttpError(400, f"{k['label']}: not a {kind}") from None


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def map_status() -> dict:
    """What the site map shows about the server: whether it is hosting, and its name."""
    with SUP.lock:
        st = SUP.status if SUP.running() else None
        return {"hosting": bool(st and st.get("hosting")), "name": (st or {}).get("name", "")}


def main() -> int:
    global SUP
    if not os.path.isfile(CONFIG):
        log(f"warning: no {CONFIG}; start from dtserver.toml.example")
    SUP = Supervisor()
    port = int(os.environ.get("DT_WEB_PORT", "8080"))
    bind = os.environ.get("DT_WEB_BIND", "0.0.0.0")
    httpd = Server((bind, port), Handler)
    threading.Thread(target=httpd.serve_forever, name="http", daemon=True).start()
    auth_user, auth_pass = web_auth_config()
    if has_users():
        log(f"web manager {VERSION} on http://{bind}:{port}/ (user accounts enabled via {users_path()}; use TLS/proxy for public access)")
    elif auth_pass:
        log(f"web manager {VERSION} on http://{bind}:{port}/ (HTTP Basic Auth enabled for user '{auth_user}'; use TLS/proxy for public access)")
    else:
        log(f"web manager {VERSION} on http://{bind}:{port}/ (LOCKED until first admin is created locally at http://127.0.0.1:{port}/)")
    dtmap.start(GAME, map_status)

    done = threading.Event()
    signal.signal(signal.SIGTERM, lambda *_: done.set())
    signal.signal(signal.SIGINT, lambda *_: done.set())
    while not done.wait(1):
        pass
    log("stopping: closing the server first")
    with SUP.lock:
        SUP.job = "shutting down"
    SUP.stop(int(os.environ.get("DT_STOP_SECONDS", "10")), os.environ.get("DT_STOP_REASON", "the server is restarting"))
    httpd.shutdown()
    return 0


if __name__ == "__main__":
    sys.exit(main())
