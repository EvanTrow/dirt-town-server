#!/usr/bin/env python3
"""Tests for the site map: the pack reader, the model builder and the map's web server.

  python -m unittest discover -s deploy/manager -p "test_*.py"

Everything here is synthetic: a made-up key in a made-up exe, a small pack, tiny meshes. No
game files are needed.
"""
from __future__ import annotations

import http.client
import json
import os
import shutil
import struct
import sys
import tempfile
import threading
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import dtassets  # noqa: E402
import dtmap  # noqa: E402

KEY = bytes((i * 37 + 11) & 0xFF for i in range(32))


def make_pack(path: str, files: dict[str, bytes], key: bytes = KEY) -> None:
    """A DIGP pack: a 32-byte header, the entries (DEFLATE when it helps), the index last; every
    byte after the magic XORed with the key by file position."""
    body = bytearray(b"\0" * 32)
    index = [struct.pack("<I", len(files))]
    for name, data in files.items():
        packed = zlib.compress(data, 9)[2:-4]  # raw DEFLATE
        flag = 1 if len(packed) < len(data) else 0
        stored = packed if flag else data
        off = len(body)
        body += dtassets._xor(stored, off, key)
        n = name.encode()
        index.append(struct.pack("<H", len(n)) + n + struct.pack("<BQQQ", flag, off, len(data), len(stored)))
    raw_index = b"".join(index)
    idx_off = len(body)
    body += dtassets._xor(raw_index, idx_off, key)
    body[0:4] = b"DIGP"
    body[4:24] = dtassets._xor(struct.pack("<IQQ", 1, idx_off, len(raw_index)), 4, key)
    with open(path, "wb") as f:
        f.write(bytes(body))


def make_exe(path: str, key: bytes = KEY) -> None:
    filler = bytes((i * 131 + 7) & 0xFF for i in range(4096))
    with open(path, "wb") as f:
        f.write(b"MZ" + filler + key + filler)


def make_mesh(nodes, subs, verts, indices) -> bytes:
    """DIGM v2. nodes: (name, parent, (x, y, z), (qx, qy, qz, qw)); subs: (node, material, first,
    count, base); verts: (x, y, z, rgba)."""
    out = bytearray(b"DIGM")
    out += struct.pack("<5I", 2, len(nodes), len(subs), len(verts), len(indices))
    for name, parent, pos, quat in nodes:
        out += name.encode().ljust(32, b"\0") + struct.pack("<i3f4f", parent, *pos, *quat)
        out += b"\0" * (64 - 32 - 4 - 12 - 16)
    for s in subs:
        out += struct.pack("<5I", *s)
    for x, y, z, rgba in verts:
        out += struct.pack("<3f3fI", x, y, z, 0.0, 1.0, 0.0, rgba)
    out += struct.pack(f"<{len(indices)}I", *indices)
    return bytes(out)


IDENT = (0.0, 0.0, 0.0, 1.0)


class PackTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def test_reads_entries_with_the_key_found_in_the_exe(self):
        files = {"a.toml": b'name = "x"\n' + b"".join(b"k%d = %d\n" % (i, i) for i in range(50)),
                 "b.bin": bytes(range(7))}
        make_pack(os.path.join(self.dir, "data.pack"), files)
        make_exe(os.path.join(self.dir, "dirttown.exe"))
        pack = dtassets.Pack(os.path.join(self.dir, "data.pack"), os.path.join(self.dir, "dirttown.exe"))
        self.assertEqual(pack.key, KEY)
        self.assertEqual(pack.read("a.toml"), files["a.toml"])
        self.assertEqual(pack.read("b.bin"), files["b.bin"])
        self.assertEqual(pack.entries["a.toml"][0], 1)  # deflated
        self.assertEqual(pack.entries["b.bin"][0], 0)   # stored
        self.assertEqual(pack.toml("a.toml")["name"], "x")

    def test_refuses_an_exe_without_the_key(self):
        make_pack(os.path.join(self.dir, "data.pack"), {"a": b"x"})
        make_exe(os.path.join(self.dir, "dirttown.exe"), key=bytes(32))
        with self.assertRaises(dtassets.PackError):
            dtassets.Pack(os.path.join(self.dir, "data.pack"), os.path.join(self.dir, "dirttown.exe"))

    def test_refuses_what_is_not_a_pack(self):
        with open(os.path.join(self.dir, "data.pack"), "wb") as f:
            f.write(b"NOPE" + bytes(60))
        make_exe(os.path.join(self.dir, "dirttown.exe"))
        with self.assertRaises(dtassets.PackError):
            dtassets.Pack(os.path.join(self.dir, "data.pack"), os.path.join(self.dir, "dirttown.exe"))


class MeshTest(unittest.TestCase):
    def test_nodes_compose_up_their_parents(self):
        turn = (0.0, 0.7071068, 0.0, 0.7071068)  # 90 degrees about y
        data = make_mesh([("root", -1, (1, 0, 0), turn), ("child", 0, (0, 0, 2), IDENT)],
                         [(1, 10, 0, 3, 0)], [(0, 0, 0, 0xFF0000FF), (1, 0, 0, 0), (0, 1, 0, 0)], [0, 1, 2])
        m = dtassets.Mesh(data)
        self.assertEqual([n[0] for n in m.nodes], ["root", "child"])
        p = dtassets._apply(m.world()[1], (0, 0, 0))
        # the child's (0, 0, 2) turned 90 degrees about y is (2, 0, 0), then the root's (1, 0, 0)
        for got, want in zip(p, (3.0, 0.0, 0.0)):
            self.assertAlmostEqual(got, want, places=5)

    def test_builder_encodes_counts_bounds_and_colours(self):
        b = dtassets.Builder()
        b.add([(0, 0, 0), (1, 0, 0), (0, 2, 0)], [(255, 0, 0)] * 3, [0, 1, 2])
        data = b.encode()
        self.assertEqual(data[:4], b"DTMM")
        ver, nv, ni = struct.unpack_from("<3I", data, 4)
        self.assertEqual((ver, nv, ni), (1, 3, 3))
        self.assertEqual(struct.unpack_from("<6f", data, 16), (0, 0, 0, 1, 2, 0))
        cols = data[40 + 36:40 + 36 + 9]
        self.assertEqual(cols, bytes([255, 0, 0] * 3))

    def test_simplify_merges_close_vertices(self):
        b = dtassets.Builder()
        # two triangles sharing an edge, with a duplicate vertex 1 mm away
        b.add([(0, 0, 0), (1, 0, 0), (0, 1, 0), (1.001, 0, 0), (1, 1, 0)], [(9, 9, 9)] * 5, [0, 1, 2, 3, 4, 2])
        b.simplify(0.05, 100)
        self.assertEqual(len(b.pos), 4)
        self.assertEqual(len(b.tri), 2)


class PlacementTest(unittest.TestCase):
    def mesh(self, nodes):
        return dtassets.Mesh(make_mesh(nodes, [(0, 10, 0, 3, 0)], [(0, 0, 0, 0)] * 3, [0, 1, 2]))

    def test_mesh_offset_is_used_as_given(self):
        m = self.mesh([("body", -1, (0, 0, 0), IDENT)])
        r, t = dtassets.Library._placement({"body": {"mesh_offset": [0, -0.91, 0.26]}}, m, m.world())
        self.assertEqual(t, (0, -0.91, 0.26))
        self.assertEqual(r, dtassets.IDENTITY[0])

    def test_a_z_up_mesh_is_turned_before_its_offset(self):
        m = self.mesh([("body", -1, (0, 0, 0), IDENT)])
        place = dtassets.Library._placement({"mesh": {"offset": [0, -0.98, 1.558]}}, m, m.world())
        # x forward, z up in the mesh: forward becomes the game's z, up its y
        for got, want in zip(dtassets._apply(place, (1, 0, 0)), (0, -0.98, 2.558)):
            self.assertAlmostEqual(got, want, places=6)
        for got, want in zip(dtassets._apply(place, (0, 0, 1)), (0, 0.02, 1.558)):
            self.assertAlmostEqual(got, want, places=6)

    def test_wheel_hubs_set_the_height(self):
        m = self.mesh([("body", -1, (0, 0, 0), IDENT), ("wheel_fl", -1, (1, 0.84, 1), IDENT),
                       ("wheel_rl", -1, (1, 0.84, -2), IDENT)])
        _, t = dtassets.Library._placement({"wheels": {"axle_y": -0.26, "radius": 0.84}}, m, m.world())
        self.assertAlmostEqual(t[1], -1.10, places=5)
        self.assertEqual(t[2], 0.0)

    def test_an_articulated_machine_is_placed_by_its_front_body(self):
        # the large loader: rear wheels at the mesh's z -0.88, hinges 0.88 (rear) and -1.32 (front)
        m = self.mesh([("rear", -1, (0, 0, 0), IDENT), ("wheel_fl", -1, (1.1, -0.45, 2.64), IDENT),
                       ("wheel_rl", -1, (1.1, -0.45, -0.88), IDENT)])
        spec = {"body": {"hinge_front_z": -1.32, "hinge_rear_z": 0.88},
                "wheels": {"hub_y": -0.4642, "rear_axle_z": -0.88, "radius": 0.92}}
        _, t = dtassets.Library._placement(spec, m, m.world())
        self.assertAlmostEqual(t[2], -2.2, places=5)
        self.assertAlmostEqual(t[1], -0.0142, places=4)


class LibraryTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        loader_mesh = make_mesh(
            [("rear", -1, (0, 0, 0), IDENT), ("bucket", 0, (0, 1, 3), IDENT)],
            [(0, 0, 0, 3, 0), (1, 1, 0, 3, 3)],
            [(0, 0, 0, 0), (1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 0, 0), (1, 0, 0, 0), (0, 0, 1, 0)],
            [0, 1, 2, 0, 1, 2])
        files = {
            "machines/crate.toml": b'[body]\ncolor = [1.0, 0.0, 0.0]\n'
                                   b'hull_boxes = [ { center = [0, 0.5, 0], half = [1, 0.5, 2] } ]\n',
            "machines/loader.toml": b'[mesh]\nfile = "loader.mesh"\n[bucket]\nhalf_width = 1.0\n',
            "machines/loader.mesh": loader_mesh,
            "trees.toml": b'[[species]]\nname = "pine"\nheight = 14.0\n',
            "fonts/Roboto-Bold.ttf": b"\x00\x01\x00\x00 a font",
            "materials/materials.toml": b'[[material]]\nname = "dirt"\ncolor = [0.5, 0.4, 0.3]\n',
        }
        make_pack(os.path.join(self.dir, "data.pack"), files)
        make_exe(os.path.join(self.dir, "dirttown.exe"))

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def test_index_lists_models_sizes_and_colours(self):
        lib = dtassets.Library(self.dir, os.path.join(self.dir, "cache"))
        idx = lib.index()
        self.assertIn("machine/crate", idx["models"])
        # a loader's bucket is a machine of its own, and leaves the loader's model
        self.assertIn("machine/loader", idx["models"])
        self.assertIn("machine/loader_bucket", idx["models"])
        self.assertEqual(idx["models"]["machine/loader"]["tris"], 1)
        self.assertEqual(idx["trees"], {"pine": {"height": 14.0}})
        self.assertEqual(list(idx["ground"]["dirt"]), [128, 102, 76])
        crate = lib.model("machine/crate")
        self.assertEqual(struct.unpack_from("<6f", crate, 16), (-1, 0, -2, 1, 1, 2))
        # the cache answers a second library without rebuilding
        again = dtassets.Library(self.dir, os.path.join(self.dir, "cache"))
        self.assertEqual(again.index()["models"].keys(), idx["models"].keys())


    def test_game_fonts_come_from_the_pack_by_their_page_names(self):
        self.assertEqual(dtassets.game_font(self.dir, "roboto-bold.ttf"), b"\x00\x01\x00\x00 a font")
        self.assertIsNone(dtassets.game_font(self.dir, "courier-prime.ttf"))  # not in this pack
        self.assertIsNone(dtassets.game_font(self.dir, "fonts/Roboto-Bold.ttf"))  # only the page names
        self.assertIsNone(dtassets.game_font(os.path.join(self.dir, "nowhere"), "roboto-bold.ttf"))


class MapServerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.mkdtemp()
        with open(os.path.join(cls.dir, "dtserver.toml"), "w") as f:
            f.write('[server]\ndata_dir = "data"\n')
        cls.export = os.path.join(cls.dir, "data", "dtmap")
        os.makedirs(cls.export)
        with open(os.path.join(cls.dir, "secret.txt"), "w") as f:
            f.write("not for the map")
        cls.httpd = dtmap.make_server(cls.dir, "127.0.0.1", 0, status=lambda: {"hosting": True, "name": "Test"})
        cls.port = cls.httpd.server_address[1]
        threading.Thread(target=cls.httpd.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        cls.httpd.shutdown()
        cls.httpd.server_close()
        shutil.rmtree(cls.dir, ignore_errors=True)

    def get(self, path, method="GET", headers=None):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        c.request(method, path, headers=headers or {})
        r = c.getresponse()
        body = r.read()
        c.close()
        return r, body

    def test_serves_the_page_with_its_security_headers(self):
        r, body = self.get("/")
        self.assertEqual(r.status, 200)
        self.assertIn(b"<html", body.lower())
        self.assertIn("default-src 'self'", r.getheader("Content-Security-Policy"))
        self.assertEqual(r.getheader("X-Frame-Options"), "DENY")

    def test_serves_nothing_off_its_list(self):
        for path in ("/../secret.txt", "/secret.txt", "/dtserver.toml", "/vendor/three/../../../map.py",
                     "/%2e%2e/secret.txt", "/api/model/../../secret", "/api/model/..%2fsecret", "/static/map/map.js",
                     "/fonts/../secret.txt", "/fonts/roboto-bold.ttf", "/fonts/data.pack"):
            r, body = self.get(path)
            self.assertEqual(r.status, 404, path)
            self.assertNotIn(b"not for the map", body)

    def test_only_reads(self):
        for method in ("POST", "PUT", "DELETE"):
            r, _ = self.get("/api/snapshot", method=method)
            self.assertEqual(r.status, 405, method)

    def test_export_files_with_etags(self):
        path = os.path.join(self.export, "ground.bin")
        if os.path.exists(path):
            os.remove(path)
        r, _ = self.get("/api/ground")
        self.assertEqual(r.status, 404)
        with open(path, "wb") as f:
            f.write(b"DTMAPG" + bytes(100))
        r, body = self.get("/api/ground")
        self.assertEqual(r.status, 200)
        self.assertEqual(body[:6], b"DTMAPG")
        etag = r.getheader("ETag")
        r, body = self.get("/api/ground", headers={"If-None-Match": etag})
        self.assertEqual(r.status, 304)
        self.assertEqual(body, b"")

    def test_snapshot_carries_age_and_hosting(self):
        with open(os.path.join(self.export, "entities.json"), "w") as f:
            json.dump({"v": 1, "site": "flower_hill", "machines": [], "players": []}, f)
        r, body = self.get("/api/snapshot")
        self.assertEqual(r.status, 200)
        snap = json.loads(body)
        self.assertEqual(snap["site"], "flower_hill")
        self.assertTrue(snap["hosting"])
        self.assertLess(snap["age_s"], 60)

    def test_turned_off_shows_nothing_of_the_site(self):
        with open(os.path.join(self.export, "entities.json"), "w") as f:
            json.dump({"v": 1, "site": "flower_hill", "machines": [{"id": 1}], "players": []}, f)
        with open(os.path.join(self.export, "ground.bin"), "wb") as f:
            f.write(b"DTMAPG" + bytes(100))
        toml = os.path.join(self.dir, "dtserver.toml")
        try:
            with open(toml, "w") as f:
                f.write('[server]\ndata_dir = "data"\n\n[map]\nenabled = false\n')
            r, body = self.get("/api/snapshot")
            self.assertEqual(r.status, 200)
            self.assertEqual(json.loads(body)["off"], True)
            self.assertNotIn(b"flower_hill", body)
            for path in ("/api/ground", "/api/objects", "/api/models", "/api/model/machine/dozer"):
                r, body = self.get(path)
                self.assertEqual(r.status, 404, path)
                self.assertNotIn(b"DTMAPG", body)
            r, _ = self.get("/")  # the page itself still loads, to say so
            self.assertEqual(r.status, 200)
        finally:
            with open(toml, "w") as f:
                f.write('[server]\ndata_dir = "data"\n')
        r, body = self.get("/api/snapshot")
        self.assertEqual(json.loads(body)["site"], "flower_hill")

    def test_unknown_models_are_refused(self):
        r, _ = self.get("/api/model/machine/NOT_A_NAME!")
        self.assertEqual(r.status, 404)


if __name__ == "__main__":
    unittest.main()
