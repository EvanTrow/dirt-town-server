#!/usr/bin/env python3
"""dtassets: the game's own models, read from the server's data.pack, as small low-poly meshes.

The site map (dtmap.py) draws machines, trees and players with these. Nothing here is shipped:
every model comes from the server's own copy of the game at run time, and the converted
meshes go to a cache folder next to the server's data, never into the game folder.

Formats (docs/re-ledger.md Q13):
  data.pack  "DIGP": a 32-byte XOR keyed by file position, raw DEFLATE per entry, index at the end.
             The key is found in the server's own dirttown.exe, so none is kept here.
  .mesh      "DIGM" v2-4: nodes (name, parent, position, rotation), submeshes, 28-byte vertices
             (position, normal, RGBA colour), u32 indices; v4 adds paint areas.
  .coarse    "DIGC": coarser index lists per submesh over the same vertices, level by level.
  .skin      "DIGS": bones, animation clips, 44-byte vertices, u32 indices at the end.

Python standard library only.
"""
from __future__ import annotations

import hashlib
import json
import math
import os
import struct
import threading
import tomllib
import zlib

VERSION = 2  # bump when the converted output changes, so caches rebuild

# ---- data.pack ------------------------------------------------------------------------------------
PACK_MAGIC = b"DIGP"


class PackError(Exception):
    pass


def _xor(data: bytes, pos: int, key: bytes) -> bytes:
    """XOR `data`, which sits at file offset `pos`, with the 32-byte key repeated by file position."""
    n = len(data)
    if n == 0:
        return data
    s = pos & 31
    stream = (key[s:] + key[:s]) * (n // 32 + 2)
    return (int.from_bytes(data, "little") ^ int.from_bytes(stream[:n], "little")).to_bytes(n, "little")


def _key_candidates(exe: bytes, header: bytes):
    """Yield 32-byte keys from the exe that could decrypt this pack header.

    The header's version field is 1, so key[4:8] = header[4:8] ^ 01 00 00 00. The exe keeps the
    key in .rdata rotated by 4 bytes (key[4:] then key[:4]); both layouts are tried.
    """
    probe = bytes([header[4] ^ 1, header[5], header[6], header[7]])
    seen = set()
    i = exe.find(probe)
    while i >= 0:
        for key in (exe[i - 4:i + 28] if i >= 4 else b"", exe[i + 28:i + 32] + exe[i:i + 28]):
            if len(key) == 32 and key not in seen:
                seen.add(key)
                yield key
        i = exe.find(probe, i + 1)


class Pack:
    """Read-only access to data.pack. Thread-safe: every read opens its own handle."""

    def __init__(self, pack_path: str, exe_path: str):
        self.path = pack_path
        st = os.stat(pack_path)
        self.size = st.st_size
        with open(pack_path, "rb") as f:
            header = f.read(32)
            if header[:4] != PACK_MAGIC:
                raise PackError(f"{pack_path} is not a DIGP pack")
            with open(exe_path, "rb") as e:
                exe = e.read()
            for key in _key_candidates(exe, header):
                ver, off, ln = struct.unpack("<IQQ", _xor(header[4:24], 4, key))
                if ver != 1 or off + ln != self.size or ln < 4:
                    continue
                f.seek(off)
                try:
                    self.entries = self._index(_xor(f.read(ln), off, key))
                except (struct.error, UnicodeDecodeError, PackError):
                    continue
                self.key = key
                return
        raise PackError("no key in dirttown.exe opens data.pack (a different game build?)")

    def _index(self, raw: bytes) -> dict:
        (count,) = struct.unpack_from("<I", raw, 0)
        if count == 0 or count > 1_000_000:
            raise PackError("bad entry count")
        o, out = 4, {}
        for _ in range(count):
            (n,) = struct.unpack_from("<H", raw, o)
            name = raw[o + 2:o + 2 + n].decode("utf-8")
            o += 2 + n
            flag, off, size, stored = struct.unpack_from("<BQQQ", raw, o)
            o += 25
            if off + stored > self.size or flag > 1 or not name or "\\" in name:
                raise PackError("bad entry")
            out[name] = (flag, off, size, stored)
        return out

    def has(self, name: str) -> bool:
        return name in self.entries

    def read(self, name: str) -> bytes:
        flag, off, size, stored = self.entries[name]
        with open(self.path, "rb") as f:
            f.seek(off)
            body = _xor(f.read(stored), off, self.key)
        data = zlib.decompress(body, -15) if flag else body
        if len(data) != size:
            raise PackError(f"{name}: {len(data)} bytes, the index says {size}")
        return data

    def toml(self, name: str) -> dict:
        return tomllib.loads(self.read(name).decode("utf-8"))


# ---- fonts ----------------------------------------------------------------------------------------
# The game's own UI fonts, which the manager's and the map's pages print in: Roboto for headings and
# buttons, Courier Prime for typed values (as on the game's start screen). Both are open-licensed and
# the game ships them unmodified; like the models, they are read from the server's own copy of the
# game, so nothing is shipped here. A page whose font can't be read falls back to the system's.
FONTS = {
    "roboto-bold.ttf": "fonts/Roboto-Bold.ttf",
    "roboto-regular.ttf": "fonts/Roboto-Regular.ttf",
    "courier-prime.ttf": "fonts/CourierPrime-Regular.ttf",
}
_font_lock = threading.Lock()
_font_pack: tuple = (None, None)  # (stamp, Pack or None)
_font_cache: dict = {}            # (stamp, name) -> bytes or None


def game_font(game_dir: str, name: str) -> bytes | None:
    """One of FONTS from the game's data.pack, or None when the game folder can't give it."""
    global _font_pack
    entry = FONTS.get(name)
    if entry is None:
        return None
    pack_path, exe_path = os.path.join(game_dir, "data.pack"), os.path.join(game_dir, "dirttown.exe")
    try:
        st, se = os.stat(pack_path), os.stat(exe_path)
    except OSError:
        return None
    stamp = (game_dir, st.st_size, int(st.st_mtime), se.st_size, int(se.st_mtime))
    with _font_lock:
        if (stamp, name) in _font_cache:
            return _font_cache[(stamp, name)]
        if _font_pack[0] != stamp:  # a game update: start over
            _font_cache.clear()
            try:
                _font_pack = (stamp, Pack(pack_path, exe_path))
            except (OSError, PackError):
                _font_pack = (stamp, None)
        data = None
        if _font_pack[1] is not None:
            try:
                data = _font_pack[1].read(entry)
            except (OSError, PackError, KeyError, zlib.error):
                data = None
        _font_cache[(stamp, name)] = data
        return data


# ---- geometry helpers -----------------------------------------------------------------------------
def quat_matrix(q):
    x, y, z, w = q
    return ((1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)),
            (2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)),
            (2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)))


def _compose(a, b):
    """(R, t) of applying b, then a."""
    ra, ta = a
    rb, tb = b
    r = tuple(tuple(sum(ra[i][k] * rb[k][j] for k in range(3)) for j in range(3)) for i in range(3))
    t = tuple(sum(ra[i][k] * tb[k] for k in range(3)) + ta[i] for i in range(3))
    return r, t


def _apply(m, p):
    r, t = m
    return (r[0][0] * p[0] + r[0][1] * p[1] + r[0][2] * p[2] + t[0],
            r[1][0] * p[0] + r[1][1] * p[1] + r[1][2] * p[2] + t[1],
            r[2][0] * p[0] + r[2][1] * p[1] + r[2][2] * p[2] + t[2])


IDENTITY = (((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)), (0.0, 0.0, 0.0))


def _inverse(m):
    r, t = m
    rt = tuple(tuple(r[j][i] for j in range(3)) for i in range(3))
    return rt, tuple(-sum(rt[i][k] * t[k] for k in range(3)) for i in range(3))


# ---- DIGM / DIGC / DIGS ---------------------------------------------------------------------------
class Mesh:
    """A parsed .mesh (DIGM v2-4)."""

    def __init__(self, data: bytes):
        if data[:4] != b"DIGM":
            raise PackError("not a DIGM mesh")
        self.version, n_nodes, n_subs, n_verts, n_idx = struct.unpack_from("<5I", data, 4)
        if self.version not in (2, 3, 4):
            raise PackError(f"DIGM version {self.version} is not known")
        o = 24
        self.nodes = []  # (name, parent, position, quaternion xyzw)
        for _ in range(n_nodes):
            name = data[o:o + 32].split(b"\0")[0].decode("utf-8", "replace")
            (parent,) = struct.unpack_from("<i", data, o + 32)
            pos = struct.unpack_from("<3f", data, o + 36)
            quat = struct.unpack_from("<4f", data, o + 48)
            self.nodes.append((name, parent, pos, quat))
            o += 64
        # submesh: node, material, first index, index count, base vertex
        self.subs = [struct.unpack_from("<5I", data, o + 20 * i) for i in range(n_subs)]
        o += 20 * n_subs
        self.verts = list(struct.iter_unpack("<3f3fI", data[o:o + 28 * n_verts]))
        o += 28 * n_verts
        self.indices = struct.unpack_from(f"<{n_idx}I", data, o)
        o += 4 * n_idx
        self.paint_names: list[str] = []
        self.sub_paint = [-1] * n_subs
        if self.version >= 4 and o + 4 <= len(data):
            (pc,) = struct.unpack_from("<I", data, o)
            o += 4
            self.paint_names = [data[o + 32 * i:o + 32 * i + 32].split(b"\0")[0].decode("utf-8", "replace")
                                for i in range(pc)]
            o += 32 * pc
            self.sub_paint = list(struct.unpack_from(f"<{n_subs}i", data, o))

    def world(self) -> list:
        """Each node's transform in model space, composed up its parents."""
        out = [None] * len(self.nodes)

        def get(i, depth=0):
            if out[i] is None:
                name, parent, pos, quat = self.nodes[i]
                local = (quat_matrix(quat), pos)
                out[i] = local if parent < 0 or parent >= len(self.nodes) or depth > 64 else _compose(get(parent, depth + 1), local)
            return out[i]

        for i in range(len(self.nodes)):
            get(i)
        return out

    def children(self) -> dict:
        kids: dict[int, list[int]] = {}
        for i, (_, parent, _, _) in enumerate(self.nodes):
            kids.setdefault(parent, []).append(i)
        return kids


def parse_coarse(data: bytes, n_subs: int):
    """A .coarse (DIGC): per level, per submesh (first, count) into its own index list."""
    if data[:4] != b"DIGC":
        raise PackError("not a DIGC file")
    levels, subs, total = struct.unpack_from("<3I", data, 16)
    if subs != n_subs:
        raise PackError(f"the coarse file has {subs} submeshes, the mesh {n_subs}")
    o = 28 + 4 * levels
    table = [[struct.unpack_from("<2I", data, o + (lv * subs + s) * 8) for s in range(subs)] for lv in range(levels)]
    o += levels * subs * 8
    indices = struct.unpack_from(f"<{total}I", data, o)
    return table, indices


def parse_skin(data: bytes):
    """A .skin (DIGS): its vertices in the bind pose (position, colour) and indices."""
    if data[:4] != b"DIGS":
        raise PackError("not a DIGS skin")
    _ver, _bones, n_verts, n_idx = struct.unpack_from("<4I", data, 4)
    io = len(data) - 4 * n_idx
    vo = io - 44 * n_verts
    if vo < 32:
        raise PackError("the skin is shorter than its counts")
    verts = [(v[0:3], v[6]) for v in struct.iter_unpack("<3f3fI4x4x8x", data[vo:io])]
    return verts, struct.unpack_from(f"<{n_idx}I", data, io)


# ---- building a model -----------------------------------------------------------------------------
class Builder:
    """Collects triangles with a colour per vertex, then simplifies and encodes them."""

    def __init__(self):
        self.pos: list[tuple] = []
        self.col: list[tuple] = []
        self.tri: list[tuple] = []

    def add(self, positions, colours, indices):
        base = len(self.pos)
        self.pos.extend(positions)
        self.col.extend(colours)
        for i in range(0, len(indices) - 2, 3):
            self.tri.append((base + indices[i], base + indices[i + 1], base + indices[i + 2]))

    def simplify(self, cell: float, max_tris: int) -> None:
        """Vertex clustering: merge vertices on a grid of `cell` metres, growing the grid until the
        model has at most `max_tris` triangles. This is what gives the map its low-poly look."""
        if not self.tri:
            return
        while True:
            groups: dict = {}
            remap = [0] * len(self.pos)
            for i, p in enumerate(self.pos):
                k = (math.floor(p[0] / cell), math.floor(p[1] / cell), math.floor(p[2] / cell))
                g = groups.get(k)
                if g is None:
                    g = groups[k] = [len(groups), 0.0, 0.0, 0.0, 0, 0, 0, 0]
                c = self.col[i]
                g[1] += p[0]; g[2] += p[1]; g[3] += p[2]
                g[4] += c[0]; g[5] += c[1]; g[6] += c[2]; g[7] += 1
                remap[i] = g[0]
            tris, seen = [], set()
            for a, b, c in self.tri:
                a, b, c = remap[a], remap[b], remap[c]
                if a == b or b == c or a == c:
                    continue
                key = (a, b, c) if a < b and a < c else (b, c, a) if b < c else (c, a, b)
                if key not in seen:
                    seen.add(key)
                    tris.append((a, b, c))
            if len(tris) <= max_tris or cell > 4:
                break
            cell *= 1.4
        pos = [None] * len(groups)
        col = [None] * len(groups)
        for g in groups.values():
            n = g[7]
            pos[g[0]] = (g[1] / n, g[2] / n, g[3] / n)
            col[g[0]] = (round(g[4] / n), round(g[5] / n), round(g[6] / n))
        # drop vertices no triangle uses
        used = sorted({i for t in tris for i in t})
        new = {o: n for n, o in enumerate(used)}
        self.pos = [pos[i] for i in used]
        self.col = [col[i] for i in used]
        self.tri = [(new[a], new[b], new[c]) for a, b, c in tris]

    def encode(self) -> bytes:
        """'DTMM' v1: counts, bounds, f32 positions, u8 RGB colours (padded to 4), u32 indices."""
        n, m = len(self.pos), len(self.tri)
        lo = [min((p[k] for p in self.pos), default=0.0) for k in range(3)]
        hi = [max((p[k] for p in self.pos), default=0.0) for k in range(3)]
        out = bytearray(b"DTMM")
        out += struct.pack("<3I6f", 1, n, m * 3, *lo, *hi)
        out += struct.pack(f"<{3 * n}f", *(c for p in self.pos for c in p))
        cols = bytes(max(0, min(255, c)) for rgb in self.col for c in rgb)
        out += cols + b"\0" * (-len(cols) % 4)
        out += struct.pack(f"<{3 * m}I", *(i for t in self.tri for i in t))
        return bytes(out)


def rgb8(c) -> tuple:
    return tuple(int(round(max(0.0, min(1.0, float(x))) * 255)) for x in c[:3])


def u32_rgb(u: int) -> tuple:
    return (u & 0xFF, (u >> 8) & 0xFF, (u >> 16) & 0xFF)


class Library:
    """Builds and caches the map's models from one game folder."""

    def __init__(self, game_dir: str, cache_dir: str):
        self.game = game_dir
        self.cache_root = cache_dir
        self.lock = threading.Lock()
        self._pack: Pack | None = None
        self._stamp = None
        self._index = None

    # -- the pack, reopened when the game is updated
    def _open(self) -> Pack:
        pack_path = os.path.join(self.game, "data.pack")
        exe_path = os.path.join(self.game, "dirttown.exe")
        st, se = os.stat(pack_path), os.stat(exe_path)
        stamp = (st.st_size, int(st.st_mtime), se.st_size, int(se.st_mtime), VERSION)
        if self._pack is None or stamp != self._stamp:
            self._pack = Pack(pack_path, exe_path)
            self._stamp = stamp
            self._index = None
        return self._pack

    def _cache_dir(self) -> str:
        h = hashlib.sha1(repr(self._stamp).encode()).hexdigest()[:12]
        d = os.path.join(self.cache_root, h)
        os.makedirs(d, exist_ok=True)
        return d

    # -- colours
    def _look(self, pack: Pack) -> dict:
        try:
            return pack.toml("look.toml")
        except (KeyError, tomllib.TOMLDecodeError):
            return {}

    def ground_colours(self) -> dict:
        pack = self._open()
        out = {}
        try:
            for m in pack.toml("materials/materials.toml").get("material", []):
                if "name" in m and "color" in m:
                    out[m["name"]] = rgb8(m["color"])
        except (KeyError, tomllib.TOMLDecodeError):
            pass
        return out

    def _material_rgb(self, look: dict, spec: dict) -> dict:
        """The flat colour of each mesh material id that has no vertex colour of its own.

        0 and 1 are the machine's paint and trim (or a paint area), 8 and 9 a tree's trunk and
        canopy, and 10 uses the vertex colours. The rest follow look.toml's [machine] colours.
        """
        m = look.get("machine", {})
        steel = rgb8(m.get("steel", [0.62, 0.65, 0.68]))
        dark = rgb8(m.get("dark", [0.16, 0.17, 0.19]))
        return {
            0: rgb8(spec.get("color", [0.88, 0.62, 0.10])),
            1: rgb8(spec.get("trim", m.get("dark", [0.33, 0.34, 0.37]))),
            2: steel,
            3: steel,
            4: dark,
            5: rgb8(m.get("glass", [0.20, 0.26, 0.34])),
            6: rgb8(m.get("lamp", [0.92, 0.94, 0.96])),
            7: rgb8(m.get("beacon", [1.0, 0.45, 0.10])),
            8: rgb8(spec.get("trunk_color", [0.40, 0.26, 0.15])),
            9: rgb8(spec.get("canopy_color", [0.20, 0.42, 0.18])),
            11: rgb8(m.get("mirror", [0.52, 0.58, 0.66])),
        }

    # -- machines
    @staticmethod
    def _placement(spec: dict, mesh: Mesh, world: list):
        """Where the game draws a machine's mesh against the pose the map gets: its first body.

        The machine files say it in a few ways. The dozer is modelled Z up with x forward, and its
        [mesh] offset is in the game's frame once it is turned. Some give [body] mesh_offset.
        For the rest, the [wheels] hub height (or axle height) against the mesh's own wheels sets
        the height; and an articulated machine's pose is its front body's, while its mesh is drawn
        from the rear body's frame or the hinge, so the axle and hinge positions set the length.
        """
        body, wheels, msh = spec.get("body", {}), spec.get("wheels", {}), spec.get("mesh", {})
        if isinstance(msh.get("offset"), list):
            return ((0.0, 1.0, 0.0), (0.0, 0.0, 1.0), (1.0, 0.0, 0.0)), tuple(float(v) for v in msh["offset"][:3])
        if isinstance(body.get("mesh_offset"), list):
            return IDENTITY[0], tuple(float(v) for v in body["mesh_offset"][:3])
        wheel_nodes = [(n[0], world[i][1]) for i, n in enumerate(mesh.nodes) if n[0].startswith("wheel")]
        y = z = 0.0
        hub = wheels.get("hub_y", wheels.get("axle_y"))
        if isinstance(hub, (int, float)):
            ys = [t[1] for _, t in wheel_nodes]
            if ys and max(ys) - min(ys) < 0.05:
                y = hub - sum(ys) / len(ys)
            elif isinstance(wheels.get("radius"), (int, float)):
                low = min((world[node][1][1] + mesh.verts[base + v][1]
                           for node, _m, first, count, base in mesh.subs if node < len(world)
                           for v in mesh.indices[first:first + count:max(1, count // 64)]), default=0.0)
                y = hub - wheels["radius"] - low
        hf, hr, rz = body.get("hinge_front_z"), body.get("hinge_rear_z"), wheels.get("rear_axle_z")
        if all(isinstance(v, (int, float)) for v in (hf, hr, rz)) and wheel_nodes:
            rear_origin = min(t[2] for _, t in wheel_nodes) - rz
            z = -(rear_origin + hr - hf)
        return IDENTITY[0], (0.0, y, z)

    def _machines(self, pack: Pack, look: dict, name: str) -> dict:
        """machine/<name>, and machine/<name>_bucket for a loader, whose bucket the game runs as
        a machine of its own (with its own pose)."""
        spec = pack.toml(f"machines/{name}.toml")
        mesh_file = spec.get("mesh", {}).get("file")
        if not mesh_file or not pack.has(f"machines/{mesh_file}"):
            data = self._boxes(spec)
            return {f"machine/{name}": data} if data else {}
        mesh = Mesh(pack.read(f"machines/{mesh_file}"))
        coarse_name = f"machines/{os.path.splitext(mesh_file)[0]}.coarse"
        coarse = None
        if pack.has(coarse_name):
            try:
                coarse = parse_coarse(pack.read(coarse_name), len(mesh.subs))
            except (PackError, struct.error):
                coarse = None
        world = mesh.world()
        kids = mesh.children()

        def subtree(root: int) -> set:
            out, stack = set(), [root]
            while stack:
                i = stack.pop()
                if i not in out:
                    out.add(i)
                    stack.extend(kids.get(i, []))
            return out

        inside = tuple(spec.get("mesh", {}).get("inside", []))
        skip = {i for i, n in enumerate(mesh.nodes) if inside and n[0].startswith(inside)}
        for i in sorted(skip):
            skip |= subtree(i)
        parts = {}
        by_name = {n[0]: i for i, n in enumerate(mesh.nodes)}
        if "bucket" in spec and "bucket" in by_name:
            parts[f"machine/{name}_bucket"] = by_name["bucket"]
            skip |= subtree(by_name["bucket"])
        mats = self._material_rgb(look, spec)
        paint = {k: rgb8(v) for k, v in spec.get("paint", {}).items() if isinstance(v, list)}
        out = {}
        whole = self._build(mesh, coarse, world, self._placement(spec, mesh, world), mats, paint,
                            lambda node: node not in skip)
        if whole:
            out[f"machine/{name}"] = whole
        for kind, root in parts.items():
            keep = subtree(root)
            data = self._build(mesh, coarse, world, _inverse(world[root]), mats, paint, lambda node: node in keep)
            if data:
                out[kind] = data
        return out

    @staticmethod
    def _build(mesh: Mesh, coarse, world: list, place, mats: dict, paint: dict, want) -> bytes | None:
        b = Builder()
        for si, (node, mat, first, count, base) in enumerate(mesh.subs):
            if node >= len(world) or not want(node):
                continue
            if coarse is not None:
                table, cidx = coarse
                cf, cc = table[-1][si]
                idx = cidx[cf:cf + cc]
            else:
                idx = mesh.indices[first:first + count]
            if not idx:
                continue
            used = sorted(set(idx))
            local = {v: n for n, v in enumerate(used)}
            flat = None
            pi = mesh.sub_paint[si]
            if 0 <= pi < len(mesh.paint_names):
                flat = paint.get(mesh.paint_names[pi], mats[0])
            elif mat != 10:
                flat = mats.get(mat)
            m = _compose(place, world[node])
            b.add([_apply(m, mesh.verts[base + v][0:3]) for v in used],
                  [flat if flat is not None else u32_rgb(mesh.verts[base + v][6]) for v in used],
                  [local[v] for v in idx])
        if not b.tri:
            return None
        b.simplify(0.05, 6000)
        return b.encode()

    def _boxes(self, spec: dict) -> bytes | None:
        """Machines whose mesh the game does not ship: their collision boxes, in their colour."""
        boxes = spec.get("body", {}).get("hull_boxes", [])
        if not boxes:
            return None
        colour = rgb8(spec.get("color", [0.6, 0.6, 0.6]))
        b = Builder()
        for box in boxes:
            cx, cy, cz = box.get("center", [0, 0, 0])
            hx, hy, hz = box.get("half", [0.5, 0.5, 0.5])
            corners = [(cx + sx * hx, cy + sy * hy, cz + sz * hz) for sx in (-1, 1) for sy in (-1, 1) for sz in (-1, 1)]
            faces = [0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1, 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3]
            b.add(corners, [colour] * 8, faces)
        return b.encode()

    # -- trees
    def _trees(self, pack: Pack, look: dict) -> dict:
        out = {}
        try:
            species = pack.toml("trees.toml").get("species", [])
        except (KeyError, tomllib.TOMLDecodeError):
            return out
        for sp in species:
            name, path = sp.get("name"), sp.get("generated") or sp.get("model")
            if not name or not path or not pack.has(path):
                continue
            mesh = Mesh(pack.read(path))
            mats = self._material_rgb(look, sp)
            world = mesh.world()
            kids = mesh.children()
            if sp.get("generated"):
                roots = [i for i, n in enumerate(mesh.nodes) if n[1] < 0 and "@" not in n[0]]
            else:  # a shared mesh: the species' own parts, by name
                by_name = {n[0]: i for i, n in enumerate(mesh.nodes)}
                roots = [by_name[p] for p in sp.get("parts", []) if p in by_name]
            for vi, root in enumerate(roots):
                # the coarsest level of detail ("name@2"), else the tree itself
                lods = sorted((c for c in kids.get(root, []) if "@" in mesh.nodes[c][0]),
                              key=lambda c: mesh.nodes[c][0])
                node = lods[-1] if lods else root
                b = Builder()
                for (n, mat, first, count, base) in mesh.subs:
                    if n != node:
                        continue
                    idx = mesh.indices[first:first + count]
                    used = sorted(set(idx))
                    local = {v: k for k, v in enumerate(used)}
                    colour = mats.get(mat)
                    m = world[n]
                    b.add([_apply(m, mesh.verts[base + v][0:3]) for v in used],
                          [colour or u32_rgb(mesh.verts[base + v][6]) for v in used],
                          [local[v] for v in idx])
                b.simplify(0.15, 400)
                out[f"tree/{name}/{vi}"] = b.encode()
        return out

    def _tree_sizes(self, pack: Pack) -> dict:
        """Each species' height in metres: its models are one unit tall, and the game scales a
        tree by its species' height times the tree's own scale."""
        try:
            species = pack.toml("trees.toml").get("species", [])
        except (KeyError, tomllib.TOMLDecodeError):
            return {}
        return {sp["name"]: {"height": float(sp.get("height", 10.0))} for sp in species if sp.get("name")}

    # -- the player figure
    def _figure(self, pack: Pack) -> bytes | None:
        try:
            fig = pack.toml("avatar.toml").get("figure", {})
        except (KeyError, tomllib.TOMLDecodeError):
            return None
        files = [fig.get("file", "avatar/bare_body.skin")] + list(fig.get("garments", []))
        b = Builder()
        for f in files:
            if not pack.has(f):
                continue
            verts, idx = parse_skin(pack.read(f))
            b.add([v[0] for v in verts], [u32_rgb(v[1]) for v in verts], idx)
        b.simplify(0.04, 900)
        return b.encode() if b.tri else None

    # -- the index
    def index(self) -> dict:
        """Builds every model once per game version (a few seconds) and returns the index."""
        with self.lock:
            pack = self._open()
            if self._index is not None:
                return self._index
            cache = self._cache_dir()
            path = os.path.join(cache, "index.json")
            if os.path.isfile(path):
                with open(path, encoding="utf-8") as f:
                    self._index = json.load(f)
                return self._index
            look = self._look(pack)
            models: dict[str, bytes] = {}
            for entry in sorted(pack.entries):
                if entry.startswith("machines/") and entry.endswith(".toml") and entry.count("/") == 1 \
                        and not entry.endswith((".walk.toml", "_rig.toml")):
                    name = entry[len("machines/"):-len(".toml")]
                    try:
                        models.update(self._machines(pack, look, name))
                    except (PackError, KeyError, struct.error, tomllib.TOMLDecodeError, ValueError):
                        pass
            models.update(self._trees(pack, look))
            fig = self._figure(pack)
            if fig:
                models["figure"] = fig
            listing = {}
            for name, data in models.items():
                digest = hashlib.sha1(data).hexdigest()[:16]
                fn = name.replace("/", "~") + ".bin"
                _write(os.path.join(cache, fn), data)
                (nv, ni) = struct.unpack_from("<2I", data, 8)
                listing[name] = {"file": fn, "hash": digest, "tris": ni // 3}
            index = {"version": VERSION, "models": listing, "ground": self.ground_colours(),
                     "trees": self._tree_sizes(pack)}
            _write(path, json.dumps(index, indent=1).encode())
            self._index = index
            return index

    def model(self, name: str) -> bytes | None:
        index = self.index()
        entry = index["models"].get(name)
        if entry is None:
            return None
        with open(os.path.join(self._cache_dir(), entry["file"]), "rb") as f:
            return f.read()


def _write(path: str, data: bytes) -> None:
    tmp = f"{path}.tmp{os.getpid()}"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, path)


if __name__ == "__main__":  # python dtassets.py <game folder> <cache folder>: build and list
    import sys
    import time
    t = time.time()
    lib = Library(sys.argv[1], sys.argv[2])
    idx = lib.index()
    for k, v in sorted(idx["models"].items()):
        print(f"{k:40s} {v['tris']:6d} tris")
    print(f"{len(idx['models'])} models in {time.time() - t:.1f} s")
