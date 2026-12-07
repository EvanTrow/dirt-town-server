#!/usr/bin/env python3
"""Locators for the site map's offsets, so the shim can find them itself after a game update.

The site map (server/worldmap.cpp) reads the game's memory at fixed offsets: fields of the game
object G (where the machines, the ground, the trees and the rocks live) and of the records inside
it. A game update moves many of them, but the code that uses them mostly keeps its shape: only
the numbers in it change. A locator is a short run of that code with every address, offset and
constant masked out except the one field it reads. At start-up the shim finds each locator in the
running game and reads the field's current value out of the instruction (worldmap.cpp, "locating
the offsets").

  gen      Picks locators from two or more builds whose values for every field are known (the
           FIELDS table below): a locator must match exactly once in every build and read that
           build's value. Writes server/worldmap_locators.inc.
  check    Runs the locators in that file against a game exe and prints what the shim will find:
           each field's value, or why it is not found. Run it on a new build before deploying.
  propose  For a new build where locators broke: finds every place an old build uses a field's
           value, finds the same code (offsets masked) in the new build, and votes on the value
           there. Then add the new build's values to FIELDS and run gen with both exes.

Needs: python -m pip install capstone pefile
Example (after a game update, with the previous exe kept):
  python tools/re/maplocators.py check  --exe 27184849=old/dirttown.exe --exe 27200000=dirttown.exe
  python tools/re/maplocators.py propose --from 27184849=old/dirttown.exe --to 27200000=dirttown.exe
  python tools/re/maplocators.py gen --exe 27184849=old/dirttown.exe --exe 27200000=dirttown.exe
"""
from __future__ import annotations

import argparse
import bisect
import collections
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

import capstone
import pefile

ROOT = Path(__file__).resolve().parents[2]
INC = ROOT / "server" / "worldmap_locators.inc"

E, G, O = 1, 2, 4  # the map's parts: entities (machines, players), ground, objects (trees, rocks)

# name: the C++ variable is k<name>. vals: build -> value. kind: "disp" (a memory operand's
# displacement) or "imm" (an immediate, e.g. a record size in an imul). ctx: where its meaning is
# known, as functions of build 27184849 (any address inside them); None = anywhere in the exe,
# only for fields of G whose values differ between the builds, so a match also proves the code
# tracked the field across an update. mnem: only instructions with this mnemonic. require: text the
# locator's signature must contain (a neighbouring instruction that pins down what is read).
# Fields not listed here (small offsets inside records: names, a rock's sink, a body's half sizes)
# stay as written in worldmap.cpp; the shim's checks on each pass catch them if they move.
FIELDS = {
    # entities
    "OwnerSlot":      dict(vals={27140130: 0x15138, 27184849: 0x153b8}, layers=E),
    "Remote":         dict(vals={27140130: 0x15258, 27184849: 0x154d8}, layers=E),
    "Driver":         dict(vals={27140130: 0x153e8, 27184849: 0x15668}, layers=E),
    "LocalSlot":      dict(vals={27140130: 0x15134, 27184849: 0x153b4}, layers=E),
    "Physics":        dict(vals={27140130: 0x4890, 27184849: 0x48c0}, layers=E | O),
    "SaveStateSlot":  dict(vals={27140130: 0x190, 27184849: 0x190}, layers=E, mnem="call",
                           ctx_vals="Physics"),
    "MachineStowed":  dict(vals={27140130: 0xa1, 27184849: 0xa1}, layers=E,
                           ctx=[0x140cd8a30]),  # the walker visibility pass
    # ground
    "Surface":        dict(vals={27140130: 0x3830, 27184849: 0x3850}, layers=G),
    "GridW":          dict(vals={27140130: 0x38cc, 27184849: 0x38ec}, layers=G),
    "GridH":          dict(vals={27140130: 0x38d0, 27184849: 0x38f0}, layers=G),
    "CellM":          dict(vals={27140130: 0x38dc, 27184849: 0x38fc}, layers=G),
    "OriginX":        dict(vals={27140130: 0x38ec, 27184849: 0x390c}, layers=G),
    "OriginZ":        dict(vals={27140130: 0x38f0, 27184849: 0x3910}, layers=G),
    "WaterDepth":     dict(vals={27140130: 0x39d0, 27184849: 0x39f0}, layers=G),
    "WaterEditCount": dict(vals={27140130: 0x3a00, 27184849: 0x3a20}, layers=G),
    "SeaOn":          dict(vals={27140130: 0x7710, 27184849: 0x7770}, layers=G),
    "SeaLevel":       dict(vals={27140130: 0x7714, 27184849: 0x7774}, layers=G),
    "Materials":      dict(vals={27140130: 0x3090, 27184849: 0x3090}, layers=G,
                           ctx=[0x140ca1250, 0x140d6d29c]),  # material colour and no-grass readers
    "MaterialSize":   dict(vals={27140130: 0x170, 27184849: 0x170}, layers=G, kind="imm",
                           ctx=[0x140ca1250, 0x140d6d29c]),
    "MatColour":      dict(vals={27140130: 0x148, 27184849: 0x14c}, layers=G,
                           ctx=[0x140ca1250, 0x1409e43f0]),
    "MatNoGrass":     dict(vals={27140130: 0x48, 27184849: 0x48}, layers=G, ctx=[0x140d6d29c, 0x140d5e59b],
                           require="48 69"),  # indexed by a material number (imul by the record size)
    # the surface's fields, from the game's own ground accessors (base cell and height)
    "SurfW":          dict(vals={27140130: 0x9c, 27184849: 0x9c}, layers=G, ctx=[0x140750230, 0x1407609d0]),
    "SurfBlocksX":    dict(vals={27140130: 0xa4, 27184849: 0xa4}, layers=G, ctx=[0x140750230, 0x1407609d0]),
    "SurfBase":       dict(vals={27140130: 0xe8, 27184849: 0xe8}, layers=G, ctx=[0x140750230]),
    "SurfHeight":     dict(vals={27140130: 0x118, 27184849: 0x118}, layers=G, ctx=[0x1407609d0]),
    "SurfEdits":      dict(vals={27140130: 0x140, 27184849: 0x140}, layers=G, ctx=[0x140750230]),
    "SurfSlots":      dict(vals={27140130: 0x1f8, 27184849: 0x1f8}, layers=G, ctx=[0x1407609d0, 0x140760ad0]),
    "SurfPool":       dict(vals={27140130: 0x230, 27184849: 0x230}, layers=G, ctx=[0x1407609d0, 0x140760ad0]),
    "SurfEditedBlock": dict(vals={27140130: 0x708, 27184849: 0x708}, layers=G, ctx=[0x140750230]),
    "SurfMirrorVer":  dict(vals={27140130: 0x818, 27184849: 0x818}, layers=G, ctx=[0x140750230, 0x1407578e0]),
    "SurfGpuVer":     dict(vals={27140130: 0x830, 27184849: 0x830}, layers=G, ctx=[0x140750230, 0x1407578e0]),
    "SurfWant":       dict(vals={27140130: 0x878, 27184849: 0x878}, layers=G, ctx=[0x140750230, 0x1407578e0]),
    # objects
    "Trees":          dict(vals={27140130: 0x106c0, 27184849: 0x10860}, layers=O),
    "Species":        dict(vals={27140130: 0x10588, 27184849: 0x10728}, layers=O),
    "Rocks":          dict(vals={27140130: 0x22b10, 27184849: 0x23178}, layers=O),
    "Bodies":         dict(vals={27140130: 0x11760, 27184849: 0x11938}, layers=O),
    "TreeSize":       dict(vals={27140130: 0x2e0, 27184849: 0x2e0}, layers=O, kind="imm",
                           ctx=[0x1411d06e0]),  # the [[fell]] op
    "SpeciesSize":    dict(vals={27140130: 0x138, 27184849: 0x138}, layers=O, kind="imm", ctx=[0x1411d06e0]),
    "TreePos":        dict(vals={27140130: 0xc0, 27184849: 0xc0}, layers=O, ctx=[0x1411d06e0]),
    "TreeBody":       dict(vals={27140130: 0x2c4, 27184849: 0x2c4}, layers=O, ctx=[0x1411d06e0]),
    "BodySize":       dict(vals={27140130: 0x480, 27184849: 0x480}, layers=O, kind="imm",
                           ctx=[0x140d01b50, 0x140cfc6c0]),  # the rock body makers
}
REF_BUILD = 27184849  # the build the ctx addresses belong to
MAX_LOCATORS = 2


# ---- the exe ---------------------------------------------------------------------------------

md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
md.detail = True


class Exe:
    def __init__(self, path: str):
        self.pe = pefile.PE(path)
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        self.img = self.pe.get_memory_mapped_image()
        t = next(s for s in self.pe.sections if s.Name.rstrip(b"\0") == b".text")
        self.tva = t.VirtualAddress
        self.text = self.img[self.tva:self.tva + t.Misc_VirtualSize]
        fns = sorted({(e.struct.BeginAddress, e.struct.EndAddress) for e in self.pe.DIRECTORY_ENTRY_EXCEPTION})
        self.starts = [a for a, _ in fns]
        self.ends = dict(fns)
        self._fn_cache: dict[int, list] = {}

    def va_of(self, text_off: int) -> int:
        return self.base + self.tva + text_off

    def fn(self, va: int) -> tuple[int, int]:
        rva = va - self.base
        i = bisect.bisect_right(self.starts, rva) - 1
        a = self.starts[i]
        return self.base + a, self.base + self.ends[a]

    def ins(self, va: int) -> list:
        a, b = self.fn(va)
        if a not in self._fn_cache:
            self._fn_cache[a] = list(md.disasm(self.img[a - self.base:b - self.base], a))
        return self._fn_cache[a]


def load(spec: str) -> tuple[int, Exe]:
    build, _, path = spec.partition("=")
    if not path:
        sys.exit(f"--exe wants BUILD=PATH, not {spec}")
    return int(build), Exe(path)


# ---- patterns --------------------------------------------------------------------------------

def field_of(i, kind: str):
    """(offset in the instruction, size, value) of the operand a field can be read from."""
    if kind == "disp" and i.disp_size and i.disp_offset:
        v = int.from_bytes(i.bytes[i.disp_offset:i.disp_offset + i.disp_size], "little", signed=True)
        return i.disp_offset, i.disp_size, v
    if kind == "imm" and i.imm_size and i.imm_offset and not i.mnemonic.startswith(("j", "call")):
        v = int.from_bytes(i.bytes[i.imm_offset:i.imm_offset + i.imm_size], "little", signed=True)
        return i.imm_offset, i.imm_size, v
    return None


def masked(win) -> list[str]:
    """Bytes of the instructions with what an update changes masked: every address, every 32-bit
    displacement and immediate, jumps, and stack offsets."""
    out = []
    for i in win:
        bs = ["%02X" % c for c in i.bytes]
        rel = i.mnemonic.startswith(("j", "call", "loop"))
        for off, size in ((i.disp_offset, i.disp_size), (i.imm_offset, i.imm_size)):
            if not off or not size:
                continue
            stack = off == i.disp_offset and any(r in i.op_str for r in ("rsp", "rbp", "rip"))
            if size >= 4 or rel or stack:
                bs[off:off + size] = ["??"] * size
        out += bs
    return out


def to_regex(pat: list[str]) -> re.Pattern:
    return re.compile(b"".join(b"." if t == "??" else re.escape(bytes([int(t, 16)])) for t in pat), re.S)


def count_hits(exe: Exe, rx: re.Pattern, limit: int = 2) -> list[int]:
    hits = []
    for m in rx.finditer(exe.text):
        hits.append(m.start())
        if len(hits) >= limit:
            break
    return hits


@dataclass
class Locator:
    sig: str
    at: int
    size: int
    fn: int  # the function it sits in, in the reference build
    score: float = 0.0
    reads: dict = field(default_factory=dict)


def read_field(exe: Exe, sig: str, at: int, size: int):
    pat = sig.split()
    hits = count_hits(exe, to_regex(pat), 2)
    if len(hits) != 1:
        return None, len(hits)
    o = hits[0] + at
    return int.from_bytes(exe.text[o:o + size], "little", signed=True), 1


# ---- gen -------------------------------------------------------------------------------------

WINDOWS = [(1, 1), (2, 1), (2, 2), (3, 2), (3, 3), (4, 4), (6, 4), (8, 6)]


def candidates(ref: Exe, name: str, spec: dict, builds: dict[int, Exe]):
    kind = spec.get("kind", "disp")
    val = spec["vals"][REF_BUILD]
    mnem = spec.get("mnem")
    fns: list[int] = []
    if spec.get("ctx"):
        fns = [ref.fn(a)[0] for a in spec["ctx"]]
    elif spec.get("ctx_vals"):
        other = FIELDS[spec["ctx_vals"]]["vals"][REF_BUILD]
        seen = set()
        for m in re.finditer(re.escape(other.to_bytes(4, "little")), ref.text):
            seen.add(ref.fn(ref.va_of(m.start()))[0])
        fns = sorted(seen)
    if fns:
        for a in fns:
            ins = ref.ins(a)
            for k, i in enumerate(ins):
                f = field_of(i, kind)
                if f and f[2] == val and (not mnem or i.mnemonic == mnem):
                    yield ins, k, f
        return
    if val < 0x80:
        raise SystemExit(f"{name}: a small value needs ctx")
    seen_at = 0
    for m in re.finditer(re.escape(val.to_bytes(4, "little")), ref.text):
        va = ref.va_of(m.start())
        ins = ref.ins(va)
        k = next((n for n, i in enumerate(ins) if i.address <= va < i.address + i.size), None)
        if k is None:
            continue
        f = field_of(ins[k], kind)
        if not f or f[2] != val or ins[k].address + f[0] != va:
            continue
        seen_at += 1
        if seen_at > 80:
            return
        yield ins, k, f


def first_byte_rarity(ref: Exe) -> dict[int, float]:
    c = collections.Counter(ref.text[::7])
    n = sum(c.values())
    return {b: c.get(b, 0) / n for b in range(256)}


def gen_field(name: str, spec: dict, builds: dict[int, Exe], rarity) -> list[Locator]:
    ref = builds[REF_BUILD]
    found: list[Locator] = []
    for ins, k, (foff, fsize, _) in candidates(ref, name, spec, builds):
        if any(l.fn == ins[0].address for l in found) and len(found) >= 1:
            continue  # one per function: two locators in one function break together
        for nb, na in WINDOWS:
            if k - nb < 0 or k + na >= len(ins):
                continue
            win = ins[k - nb:k + na + 1]
            pat = masked(win)
            at = ins[k].address - win[0].address + foff
            pat[at:at + fsize] = ["??"] * fsize
            sig = " ".join(pat)
            if spec.get("require") and spec["require"] not in sig:
                continue
            reads, ok = {}, True
            for b, exe in builds.items():
                v, n = read_field(exe, sig, at, fsize)
                if n != 1 or v != spec["vals"][b]:
                    ok = False
                    break
                reads[b] = v
            if ok:
                fixed = sum(t != "??" for t in pat)
                score = len(pat) + 40 * rarity[int(pat[0], 16)] - 0.1 * fixed
                found.append(Locator(sig, at, fsize, ins[0].address, score, reads))
                break
        if len(found) >= 6:
            break
    found.sort(key=lambda l: l.score)
    picked: list[Locator] = []
    for l in found:
        if all(p.fn != l.fn for p in picked):
            picked.append(l)
        if len(picked) >= MAX_LOCATORS:
            break
    return picked


def cmd_gen(args):
    builds = dict(load(s) for s in args.exe)
    if REF_BUILD not in builds:
        sys.exit(f"gen needs build {REF_BUILD} (the ctx addresses are in it)")
    missing = [n for n, s in FIELDS.items() if any(b not in s["vals"] for b in builds)]
    if missing:
        sys.exit("no values for these builds in FIELDS: " + ", ".join(missing))
    rarity = first_byte_rarity(builds[REF_BUILD])
    rows, weak = [], []
    for name, spec in FIELDS.items():
        locs = gen_field(name, spec, builds, rarity)
        print(f"{name:16s} {len(locs)} locator(s)" + "".join(f"\n    {l.sig}  @{l.at}" for l in locs), flush=True)
        if len(locs) < 2:
            weak.append(name)
        rows.append((name, spec, locs))
    lines = [
        "// Generated by tools/re/maplocators.py gen from game builds "
        + ", ".join(str(b) for b in sorted(builds)) + ". Do not edit: run the tool.",
        "// Each field: where its value sits in the game's code. A signature must match exactly once in",
        "// .text; the field is read (signed, `size` bytes) at `at` bytes into the match.",
        f"constexpr int kLocatorBuilds[] = {{{', '.join(str(b) for b in sorted(builds))}}};",
        "const MapField kMapFields[] = {",
    ]
    for name, spec, locs in rows:
        ls = ", ".join(f'{{"{l.sig}", {l.at}, {l.size}}}' for l in locs)
        lay = "|".join(n for bit, n in ((E, "kPartEntities"), (G, "kPartGround"), (O, "kPartObjects"))
                       if spec["layers"] & bit)
        lines.append(f'    {{"{name}", &k{name}, {lay}, {{{ls}}}}},')
    lines.append("};")
    INC.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print(f"wrote {INC.relative_to(ROOT)}" + (f"; fewer than 2 locators: {', '.join(weak)}" if weak else ""))


# ---- check -----------------------------------------------------------------------------------

def parse_inc() -> list[tuple[str, list[tuple[str, int, int]]]]:
    out = []
    for m in re.finditer(r'\{"(\w+)", &k\w+, [\w|]+, \{(.*)\}\},', INC.read_text(encoding="utf-8")):
        locs = [(s, int(a), int(z)) for s, a, z in re.findall(r'\{"([0-9A-F? ]+)", (\d+), (\d+)\}', m.group(2))]
        out.append((m.group(1), locs))
    return out


def cmd_check(args):
    for spec in args.exe:
        build, exe = load(spec)
        print(f"== build {build}")
        bad = 0
        for name, locs in parse_inc():
            vals, notes = set(), []
            for sig, at, size in locs:
                v, n = read_field(exe, sig, at, size)
                if v is None:
                    notes.append(f"{n} matches")
                else:
                    vals.add(v)
                    notes.append(hex(v))
            known = FIELDS.get(name, {}).get("vals", {}).get(build)
            if len(vals) == 1:
                v = vals.pop()
                tag = "" if known is None else ("  (as known)" if known == v else f"  (FIELDS says {known:#x})")
                print(f"  {name:16s} {v:#x}  [{', '.join(notes)}]{tag}")
            else:
                bad += 1
                why = "locators disagree" if vals else "not found"
                print(f"  {name:16s} {why}  [{', '.join(notes)}]")
        print(f"  {bad} field(s) the shim will not find in this build" if bad else "  every field found")


# ---- propose ---------------------------------------------------------------------------------

def cmd_propose(args):
    fb, old = load(args.from_)
    nb, new = load(args.to)
    for name, spec in FIELDS.items():
        if fb not in spec["vals"]:
            continue
        x, kind = spec["vals"][fb], spec.get("kind", "disp")
        votes, sites = collections.Counter(), 0
        for m in re.finditer(re.escape(x.to_bytes(4, "little")), old.text):
            va = old.va_of(m.start())
            ins = old.ins(va)
            k = next((n for n, i in enumerate(ins) if i.address <= va < i.address + i.size), None)
            if k is None:
                continue
            f = field_of(ins[k], kind)
            if not f or f[2] != x or ins[k].address + f[0] != va:
                continue
            sites += 1
            if sites > 150:
                break
            win = ins[max(0, k - 5):k + 5]
            pat = masked(win)
            at = ins[k].address - win[0].address + f[0]
            pat[at:at + f[1]] = ["??"] * f[1]
            hits = count_hits(new, to_regex(pat), 2)
            if len(hits) == 1:
                o = hits[0] + at
                votes[int.from_bytes(new.text[o:o + f[1]], "little", signed=True)] += 1
        if x < 0x80 and kind == "disp" or not votes:
            print(f"{name:16s} {x:#x} -> ?  ({sites} sites, no vote; check by hand: diff its ctx functions)")
            continue
        top = votes.most_common(3)
        share = top[0][1] / sum(votes.values())
        flag = "" if share > 0.8 and top[0][1] >= 5 else "   <- weak: check by hand"
        print(f"{name:16s} {x:#x} -> {top[0][0]:#x}  votes {', '.join(f'{v:#x}x{c}' for v, c in top)} "
              f"of {sites} sites{flag}")
    print("Same-value fields of records (sizes, small offsets) need a look at the functions named in FIELDS ctx.")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("gen")
    g.add_argument("--exe", action="append", required=True, help="BUILD=PATH, two or more")
    c = sub.add_parser("check")
    c.add_argument("--exe", action="append", required=True, help="BUILD=PATH")
    p = sub.add_parser("propose")
    p.add_argument("--from", dest="from_", required=True, help="BUILD=PATH with known values")
    p.add_argument("--to", required=True, help="BUILD=PATH of the new build")
    args = ap.parse_args()
    {"gen": cmd_gen, "check": cmd_check, "propose": cmd_propose}[args.cmd](args)


if __name__ == "__main__":
    main()
