// The live site map (RE ledger Q12). The shim reads the running site out of game memory on the
// game thread and writes three files into <data_dir>/dtmap/, which deploy/manager/dtmap.py serves:
//   entities.json  machines and players, every [map] interval_s (2 s)
//   objects.json   trees and rocks, checked every ground_interval_s (2 s), written when they change;
//                  the text is made on the writer thread, so the game thread only reads and hashes
//   ground.bin     the ground's height, top material, grass and water (DTMAPG), read every
//                  ground_interval_s (2 s), a few rows a tick so no tick stalls, written when changed
// Every read goes through SafeRead, so a wrong offset yields bad values, never a crash. The offsets
// are found in the running game's code at start-up (see "where the game keeps things"), and each
// pass checks what it reads before it calls into the game (a machine's save state, a body's pose) or
// writes the one thing it writes: the ground's per-block "copy me" flag, as the game itself sets it.
#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../common/aob.h"
#include "../common/log.h"
#include "server.h"

namespace dt::srv {

namespace {

// ---- where the game keeps things (docs/re-ledger.md Q12) ------------------------------------
//
// The offsets below are build 27184849's. Most of them are not trusted as written: at start-up the
// shim finds each one in the running game's own code (worldmap_locators.inc, made by
// tools/re/maplocators.py) and reads its current value there, so a game update that only moves
// fields keeps the map working. A field whose locators all fail keeps its written value only in
// the build it was written for; otherwise the part of the map that needs it stays off. Every pass
// also checks what it reads (names, sizes, record counts) before it uses or writes anything.

enum : unsigned { kPartEntities = 1, kPartGround = 2, kPartObjects = 4 };
struct Locator {
    const char* sig;  // must match exactly once in .text
    int at;           // where the field's value sits in the match
    int size;         // 1 or 4 bytes, signed
};
struct MapField {
    const char* name;
    std::uintptr_t* value;
    unsigned parts;  // what needs it
    Locator locs[3];
};
constexpr int kWrittenForBuild = 27184849;


// The walker visibility pass 0x140c8ddb0 reads the machines vector; its offset is taken from the
// pass's first instructions. The pass is found from its one call, in the per-tick figure pass:
// Build 27366926 at 0x140cff5d7: cmp byte [r13+0x15caa],0; jne +8; mov rcx,r13; call <..>; mov rcx,r13; call <visibility>; test r15b,r15b
constexpr const char* kStowCallSig =
    "41 80 BD ?? ?? ?? ?? 00 75 08 4C 89 E9 E8 ?? ?? ?? ?? 4C 89 E9 E8 ?? ?? ?? ?? 45 84 FF";
constexpr int kStowCallOffset = 21;
// The visibility pass opens with: mov rbp,[rcx+machines_end]; mov rdx,[rcx+machines_begin]
constexpr const char* kStowHeadSig = "48 8B A9 ?? ?? ?? ?? 48 8B 91 ?? ?? ?? ??";

// The play frame 0x140790490 runs the hosted session's message pump 0x140b5c3b0 once a frame,
// with the session and the game object:
//   mov byte [rsp+..],al; jmp ..; mov rcx,[rsp+session]; mov rdx,r14; call <pump>
// That call is redirected through PumpHook, which reads the map after the pump returns, on the
// game's thread, between ticks. (The figure pass itself does not run on a server with nobody on
// foot locally, so it cannot carry the hook.)
// Build 27184849: the play frame's call is at 0x1407cf204 into the pump 0x140b9d390, with G in rbx:
//   jmp ..; mov rcx,[rsp+session]; mov rdx,rbx; call <pump>; jmp ..
// Build 27140130 matched "88 84 24 ?? ?? 00 00 E9 ?? ?? ?? ?? 48 8B 8C 24 ?? ?? ?? ?? 4C 89 F2 E8" + 23.
// The pump itself, which keeps its shape better than the call site: after saving xmm6..xmm11 it
// takes the session and G (mov rsi,rcx; mov r14,rdx) and tests a byte flag of the session. The
// play frame's call into it is the one that loads the session from a frame of 64 KB or more:
//   mov rcx,[rsp+session]; mov rdx,<G>; call <pump>   (matches once in builds 27140130 and 27184849)
// The call site's signature below is the fallback.
constexpr const char* kPumpSig = "C5 78 11 9C 24 ?? ?? 00 00 48 89 ?? ?? 89 ?? 80 B9 ?? ?? 00 00 00 74";
constexpr const char* kPumpCallSig =
    "E9 ?? ?? ?? ?? 48 8B 8C 24 ?? ?? ?? 00 4C 89 ?? E8 ?? ?? ?? ?? E9";
constexpr int kPumpCallOffset = 16;
// The pump opens with mov rsi,rcx ... mov rdx,[rsi+players_begin] ... cmp rdx,[rsi+players_end]

// The game object (G). Offsets read by the game's own code, named by what reads them.
// Build 27184849. docs/re-ledger.md (Q12) has the table with build 27140130's values.
constexpr std::uintptr_t kFirstWalker = 0x14e10;   // u32: machine index of slot 0's walker
constexpr std::uintptr_t kControlled = 0x152ec;    // i32: the local player's machine
constexpr std::uintptr_t kControlMode = 0x152f0;   // i32: 2 = on foot
std::uintptr_t kLocalSlot = 0x153b4;     // i32: the server's own slot (0)
std::uintptr_t kOwnerSlot = 0x153b8;     // i32[machine]: the player slot that runs it: a
                                                   // walker's player, or who drives a machine
constexpr std::uintptr_t kStateRecs = 0x153d0;     // 400 bytes per machine; +0xa8 float stowed
std::uintptr_t kRemote = 0x154d8;        // u8[machine]: run by a remote player (their walker,
                                                   // or a machine they drive; seen with a player joined)
std::uintptr_t kDriver = 0x15668;        // u8[machine]: slot + 1; stays 0 while a remote
                                                   // player drives, so kOwnerSlot + kRemote decide
std::uintptr_t kPhysics = 0x48c0;        // the physics world the save path passes along
std::uintptr_t kSaveStateSlot = 0x190;   // machine vtable: SaveState(machine, physics, out)
                                                   // writes body 0's double x,y,z then float quat
                                                   // first, as the save does (RE ledger Q12b)
constexpr std::uintptr_t kMachineName = 0x08;      // machine: std::string class name
std::uintptr_t kMachineStowed = 0xa1;    // machine: u8, stowed (hidden, no collision)

// Ground (the CPU mirror the physics and the site map read; RE ledger Q12c).
std::uintptr_t kSurface = 0x3850;        // the surface object S inside G
std::uintptr_t kMaterials = 0x3090;      // vector<Material>, 0x170 bytes each
std::uintptr_t kMaterialSize = 0x170;
std::uintptr_t kMatNoGrass = 0x48;       // u8: grass never shows on it
std::uintptr_t kMatColour = 0x14c;       // float r, g, b: its colour on the site map
std::uintptr_t kGridW = 0x38ec;          // u32 cells across (x)
std::uintptr_t kGridH = 0x38f0;          // u32 cells down (z)
std::uintptr_t kCellM = 0x38fc;          // float metres a cell (0.25)
std::uintptr_t kOriginX = 0x390c;        // i32 cells
std::uintptr_t kOriginZ = 0x3910;        // i32 cells
std::uintptr_t kWaterDepth = 0x39f0;     // float[cell]
std::uintptr_t kWaterEdits = 0x3a18;     // unordered_map<u32 cell, float> first node
std::uintptr_t kWaterEditCount = 0x3a20;
std::uintptr_t kSeaOn = 0x7770;          // u8: the site has a water level
std::uintptr_t kSeaLevel = 0x7774;       // float m
// S, the surface: per-cell base records, a height field, and per 32x32 block a list of slots
// in a pool of edited cells (FUN_14072fc50 height, FUN_14072fd50 top cell, FUN_14071f470 base).
std::uintptr_t kSurfW = 0x9c;            // u32 cells across
std::uintptr_t kSurfBlocksX = 0xa4;      // u32 blocks across
std::uintptr_t kSurfBase = 0xe8;         // Cell[cell], 0x20 bytes
std::uintptr_t kSurfHeight = 0x118;      // float[cell]
std::uintptr_t kSurfEdits = 0x140;       // list of edited base cells: key +0x10, cell +0x20
std::uintptr_t kSurfSlots = 0x1f8;       // vector<u32>[block]
std::uintptr_t kSurfPool = 0x230;        // Cell[slot * 1024 + cell in block]
std::uintptr_t kSurfEditedBlock = 0x708; // u32[block]: base cells edited
std::uintptr_t kSurfMirrorVer = 0x818;   // u32[block]
std::uintptr_t kSurfGpuVer = 0x830;      // u32[block]
std::uintptr_t kSurfWant = 0x878;        // u8[block]: bit 0 asks for a fresh copy

// Trees: vector<Tree> of 0x2e0 bytes; species vector of 0x138 bytes led by a std::string name.
std::uintptr_t kTrees = 0x10860;
std::uintptr_t kTreeSize = 0x2e0;
constexpr std::uintptr_t kTreeCount = 0x16920;     // u64, counts trees added (a change stamp)
std::uintptr_t kSpecies = 0x10728;
std::uintptr_t kSpeciesSize = 0x138;
constexpr std::uintptr_t kSpeciesHeight = 0x24;    // float m (trees.toml height; +0x20 trunk_radius)
constexpr std::uintptr_t kSpeciesRootDepth = 0x34; // float m (root_depth)
// Tree: u32 species, float scale, u32 seed, u32 variant (the species' mesh part), float4 tilt
// quaternion (+0x10), float yaw in radians (+0x20), double x, y, z (+0xc0), u8 standing (+0xe0).
constexpr std::uintptr_t kTreeScale = 0x04;
constexpr std::uintptr_t kTreeVariant = 0x0c;
constexpr std::uintptr_t kTreeTilt = 0x10;
constexpr std::uintptr_t kTreeYaw = 0x20;
std::uintptr_t kTreePos = 0xc0;
constexpr std::uintptr_t kTreeStanding = 0xe0;
constexpr std::uintptr_t kTreeSpan = 0xe4;        // float from, to: the part of the tree this record is,
                                                   // as fractions of its height (0, 1 for a whole tree)
std::uintptr_t kTreeBody = 0x2c4;        // u32 Jolt body ID: a static body while it stands,
                                                   // a new moving one once it is felled
// A tree's body sits (height - root depth) x scale / 2 up its trunk from the tree's base, in the
// tree's own frame, also for each cut piece of it: the [[fell]] op 0x141171460 places a log's body
// at butt + rotation x (0, that, 0), and a standing tree's body is there with the tilt as its rotation.
// So the base of a felled tree or piece is its body less that offset, with the body's rotation; the
// record keeps where it stood. (Checked: a cut piece's record point +0x40 is the middle of its span
// in that frame, and +0x60 the whole tree's tip.)

// Rocks: vector<Rock> of 0x60 bytes that the site's rock pass 0x140cb8d80 fills from its [[rock]]
// editor ops and its "rocks" features (its caller passes G+0x22b10). Rock: float x, z; float sink
// (+0x08); float4 quaternion (+0x10); float half extents x, y, z (+0x20); u32 material (+0x30);
// i32 variant (+0x34; below 0, a hash of x and z picks one of five); float y (+0x38; NaN: on the
// ground, at ground + sink + half height, as 0x140cb6cc0 places it); i32 editor op (+0x44).
std::uintptr_t kRocks = 0x23178;
constexpr std::uintptr_t kRockSize = 0x60;
constexpr std::uintptr_t kRockSink = 0x08;
constexpr std::uintptr_t kRockQuat = 0x10;
constexpr std::uintptr_t kRockHalf = 0x20;
constexpr std::uintptr_t kRockVariant = 0x34;
constexpr std::uintptr_t kRockY = 0x38;
constexpr int kRockVariants = 5;
// The rock list keeps where the site put each rock. Where a rock is now is its Jolt body's: every
// loose piece of rock has a 0x480-byte record in the vector at G+0x11760, appended when its body is
// made by 0x140cb57b0 (a site rock), 0x140cb0280 (one taken out of the ground) or 0x140cb1150
// (blast and split pieces). Record: u32 body ID (+0), float half sizes (+0x10), u32 material
// (+0x2c), double x, y, z where it was made (+0x40), u32 variant (+0x70), vector<float4> its own
// hull points in metres (+0x78; empty: the variant's unit hull scaled by the half sizes, as the
// shape builder 0x14031a5a0 does; at most 32 points).
std::uintptr_t kBodies = 0x11938;
std::uintptr_t kBodySize = 0x480;
constexpr std::uintptr_t kBodyHalf = 0x10;
constexpr std::uintptr_t kBodyVariant = 0x70;
constexpr std::uintptr_t kBodyOwnPoints = 0x78;
constexpr std::size_t kMaxOwnPoints = 32;
// 0x1402e3a50(physics, body ID, out): the game's read of a Jolt body through its body interface:
// double x, y, z, float rotation x, y, z, w, then the velocities (0x40 bytes in all). The machines'
// save-state calls read their bodies through it. A body that is gone reads as (0, 0, 0).
constexpr const char* kBodyPoseSig =
    "41 56 57 56 53 48 81 EC A8 00 00 00 C5 F8 11 74 24 70 C5 F8 11 BC 24 80 00 00 00 C5 78 11 84 24 90 00 00 00 "
    "48 8B 41 28 48 8B 78 38";
// The five unit hulls (vector<float4>[5], points in about -1..1) are a static the rock size
// function 0x14031bcf0 builds on first use; it is found from that function's guard byte test:
//   mov dword [rcx+0xc],0; movzx eax,byte [rip+guard]; mov r9,rcx; test al,al; je ..; vcvtss2sd
// and the hulls follow the guard (guard + 8).
constexpr const char* kRockHullSig =
    "C7 41 0C 00 00 00 00 0F B6 05 ?? ?? ?? ?? 49 89 C9 84 C0 0F 84 ?? ?? ?? ?? C5 E2 5A C3";

#include "worldmap_locators.inc"

// ---- safe reads ----------------------------------------------------------------------------

bool SafeRead(const void* src, void* dst, std::size_t n) {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <class T>
T Rd(std::uintptr_t a, T def = T{}) {
    T v;
    return a && SafeRead(reinterpret_cast<const void*>(a), &v, sizeof v) ? v : def;
}

// libstdc++ std::string: data pointer, then length.
std::string RdStr(std::uintptr_t s, std::size_t maxLen = 200) {
    auto p = Rd<std::uintptr_t>(s);
    auto n = Rd<std::uint64_t>(s + 8);
    if (!p || n == 0 || n > maxLen) return {};
    std::string out(std::size_t(n), '\0');
    return SafeRead(reinterpret_cast<const void*>(p), out.data(), out.size()) ? out : std::string{};
}

struct Vec {
    std::uintptr_t begin = 0, end = 0;
    std::size_t Count(std::size_t stride) const {
        return end > begin && (end - begin) % stride == 0 ? (end - begin) / stride : 0;
    }
};
Vec RdVec(std::uintptr_t a) { return {Rd<std::uintptr_t>(a), Rd<std::uintptr_t>(a + 8)}; }
// An empty vector, or one whose length is a whole number of records, at most `most` of them.
bool Fits(const Vec& v, std::size_t stride, std::size_t most) {
    if (!v.begin && !v.end) return true;
    return v.begin && v.end >= v.begin && (v.end - v.begin) % stride == 0 && (v.end - v.begin) / stride <= most;
}

std::string Num(double v, int decimals = 2) {
    if (!std::isfinite(v)) return "0";
    char b[48];
    std::snprintf(b, sizeof b, "%.*f", decimals, v);
    return b;
}

// ---- hooks -----------------------------------------------------------------------------------

aob::Region g_text;  // the game's code
using Fn4 = std::uint64_t (*)(void*, void*, void*, void*);
Fn4 g_pump = nullptr;
std::uintptr_t g_machines = 0;  // offset of the machines vector in G, from the visibility pass
std::uintptr_t g_players = 0;   // offset of the players vector in the session, from the pump

std::uintptr_t g_session = 0, g_sessionGame = 0;  // valid only inside PumpHook

std::mutex g_mu;  // guards g_state and the status strings below
std::string g_state = "not installed";
std::atomic<bool> g_probe{false};
std::atomic<bool> g_now{false};

// ---- the map's three parts -------------------------------------------------------------------
// Each part goes off alone: for good when its offsets were not found at start-up, or for a pass
// when what it reads fails its checks (a site still loading, or an offset that moved unseen).
constexpr const char* kPartNames[3] = {"machines and players", "ground", "trees and rocks"};
std::atomic<unsigned> g_partsMissing{0}, g_partsBad{0};
std::string g_partWhy[3];  // guarded by g_mu

int PartIndex(unsigned part) { return part == kPartEntities ? 0 : part == kPartGround ? 1 : 2; }
bool PartOn(unsigned part) { return !(g_partsMissing.load() & part); }

// Records a pass's checks; logs only when a part goes bad or recovers.
bool PartCheck(unsigned part, bool ok, const std::string& why = {}) {
    unsigned before = g_partsBad.load();
    if (ok == !(before & part)) return ok;
    int i = PartIndex(part);
    if (ok) {
        g_partsBad &= ~part;
        DT_INFO("map: %s back on: what it reads checks out again", kPartNames[i]);
    } else {
        g_partsBad |= part;
        {
            std::lock_guard lk(g_mu);
            g_partWhy[i] = why;
        }
        DT_WARN("map: %s paused: %s", kPartNames[i], why.c_str());
    }
    return ok;
}

// "; ground off: ..." for the parts that are off, for the console and the web page.
std::string PartsNote() {  // call with g_mu held
    std::string out;
    unsigned off = g_partsMissing.load() | g_partsBad.load();
    for (int i = 0; i < 3; ++i)
        if (off & (1u << i))
            out += std::string("; ") + kPartNames[i] + ((g_partsMissing.load() >> i) & 1 ? " off: " : " paused: ") + g_partWhy[i];
    return out;
}

// A name the game gave a material, species or machine: short, lower case, digits and _.
bool PlausibleName(const std::string& n) {
    if (n.empty() || n.size() > 48) return false;
    for (char c : n)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    return true;
}

void OnTick(std::uintptr_t game);

std::uint64_t PumpHook(void* a, void* b, void* c, void* d) {
    std::uint64_t r = g_pump(a, b, c, d);
    g_session = reinterpret_cast<std::uintptr_t>(a);
    g_sessionGame = reinterpret_cast<std::uintptr_t>(b);
    OnTick(g_sessionGame);
    g_session = g_sessionGame = 0;
    return r;
}

// A page within rel32 reach of `nearTo` holding: mov rax, target; jmp rax
std::uint8_t* NearJump(void* nearTo, void* target) {
    std::uint8_t* mem = nullptr;
    auto base = reinterpret_cast<std::uintptr_t>(nearTo) & ~std::uintptr_t(0xFFFF);
    for (std::uintptr_t step = 1; step < 0x6000 && !mem; ++step)
        for (int dir : {-1, 1}) {
            std::uintptr_t a = base + std::uintptr_t(dir) * step * 0x10000;
            mem = static_cast<std::uint8_t*>(
                VirtualAlloc(reinterpret_cast<void*>(a), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
            if (mem) break;
        }
    if (!mem) return nullptr;
    std::uint8_t code[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    auto t = reinterpret_cast<std::uint64_t>(target);
    std::memcpy(code + 2, &t, 8);
    std::memcpy(mem, code, sizeof code);
    FlushInstructionCache(GetCurrentProcess(), mem, sizeof code);
    return mem;
}

// Finds the one `call rel32` at signature + offset; returns the call instruction or null.
std::uint8_t* FindCall(const char* sig, int offset, std::string* why) {
    auto pat = aob::ParsePattern(sig);
    auto hits = aob::FindAll(aob::ModuleSection(nullptr, ".text"), *pat, 4);
    if (hits.size() != 1) {
        *why = "signature matched " + std::to_string(hits.size()) + " time(s) in game build " + std::to_string(Cfg().buildId);
        return nullptr;
    }
    std::uint8_t* call = hits[0] + offset;
    if (call[0] != 0xE8) {
        *why = "no call at the signature";
        return nullptr;
    }
    return call;
}

std::uint8_t* CallTarget(std::uint8_t* call) {
    std::int32_t rel;
    std::memcpy(&rel, call + 1, 4);
    return call + 5 + rel;
}

bool Redirect(std::uint8_t* call, void* hook, std::string* why) {
    std::uint8_t* stub = NearJump(call, hook);
    if (!stub) {
        *why = "no memory for the hook near the game";
        return false;
    }
    std::int64_t rel = reinterpret_cast<std::int64_t>(stub) - reinterpret_cast<std::int64_t>(call + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) {
        *why = "the hook landed too far from the game";
        return false;
    }
    std::int32_t r32 = std::int32_t(rel);
    if (!aob::WriteCode(call + 1, &r32, 4)) {
        *why = "VirtualProtect failed";
        return false;
    }
    return true;
}

bool FindMachines(std::string* why) {
    std::uint8_t* call = FindCall(kStowCallSig, kStowCallOffset, why);
    if (!call) return false;
    std::uint8_t* fn = CallTarget(call);
    auto head = aob::ParsePattern(kStowHeadSig);
    auto hits = aob::FindAll({fn, 0x40}, *head, 2);
    if (hits.size() != 1) {
        *why = "the called function is not the walker visibility pass";
        return false;
    }
    std::int32_t endOff, beginOff;
    std::memcpy(&endOff, hits[0] + 3, 4);
    std::memcpy(&beginOff, hits[0] + 10, 4);
    if (endOff != beginOff + 8 || beginOff <= 0) {
        *why = "the visibility pass does not read a machines vector";
        return false;
    }
    g_machines = std::uintptr_t(beginOff);
    return true;
}

// The play frame's call into the pump, found from the pump (kPumpSig); null when not exactly one.
std::uint8_t* FindPumpCall(std::string* why) {
    auto pat = aob::ParsePattern(kPumpSig);
    auto hits = aob::FindAll(g_text, *pat, 2);
    if (hits.size() != 1) {
        *why = "the pump matched " + std::to_string(hits.size()) + " time(s)";
        return nullptr;
    }
    DWORD64 image = 0;
    auto* rf = RtlLookupFunctionEntry(DWORD64(reinterpret_cast<std::uintptr_t>(hits[0])), &image, nullptr);
    if (!rf) {
        *why = "the pump has no unwind entry";
        return nullptr;
    }
    std::uint8_t* fn = reinterpret_cast<std::uint8_t*>(image + rf->BeginAddress);
    std::uint8_t* const end = g_text.base + g_text.size - 5;
    std::uint8_t* found = nullptr;
    int n = 0;
    for (std::uint8_t* q = g_text.base + 11; q && q <= end; ++q) {
        q = static_cast<std::uint8_t*>(std::memchr(q, 0xE8, std::size_t(end - q) + 1));
        if (!q) break;
        std::int32_t rel, frame;
        std::memcpy(&rel, q + 1, 4);
        if (q + 5 + rel != fn) continue;
        const std::uint8_t* m = q - 11;  // mov rcx,[rsp+d32] (48 8B 8C 24 d32); mov rdx,r64 (48/4C 89 ..)
        std::memcpy(&frame, m + 4, 4);
        if (m[0] == 0x48 && m[1] == 0x8B && m[2] == 0x8C && m[3] == 0x24 && frame >= 0x10000 &&
            (m[8] == 0x48 || m[8] == 0x4C) && m[9] == 0x89) {
            found = q;
            ++n;
        }
    }
    if (n != 1) {
        *why = "the pump has " + std::to_string(n) + " call(s) from a play frame";
        return nullptr;
    }
    return found;
}

bool InstallPump(std::string* why) {
    std::string viaPump;
    std::uint8_t* call = FindPumpCall(&viaPump);
    if (!call) {
        call = FindCall(kPumpCallSig, kPumpCallOffset, why);
        if (!call) {
            *why = viaPump + "; call site: " + *why;
            return false;
        }
        DT_WARN("map: found the pump's call by its call site (%s)", viaPump.c_str());
    }
    std::uint8_t* fn = CallTarget(call);
    // mov rdx,[rsi+d] (48 8B 96 d32) then cmp rdx,[rsi+d+8] (48 3B 96 d32) near the start
    for (std::uint8_t* p = fn; p < fn + 0x180; ++p) {
        if (p[0] != 0x48 || p[1] != 0x8B || p[2] != 0x96) continue;
        std::int32_t d;
        std::memcpy(&d, p + 3, 4);
        for (std::uint8_t* q = p + 7; q < p + 0x40; ++q) {
            std::int32_t d2;
            std::memcpy(&d2, q + 3, 4);
            if (q[0] == 0x48 && q[1] == 0x3B && q[2] == 0x96 && d2 == d + 8 && d > 0) {
                g_players = std::uintptr_t(d);
                g_pump = reinterpret_cast<Fn4>(fn);
                return Redirect(call, reinterpret_cast<void*>(&PumpHook), why);
            }
        }
    }
    *why = "the pump does not read a players vector";
    return false;
}

// ---- the file writer -------------------------------------------------------------------------

std::mutex g_wmu;
std::condition_variable g_wcv;
// A job's text, or a function the writer thread calls to make it (so formatting stays off the game
// thread). A function that returns nothing writes nothing.
struct WriteJob {
    std::string name, data;
    std::function<std::string()> make;
};
std::deque<WriteJob> g_wq;
std::thread g_writer;
std::wstring g_dir;

std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(std::size_t(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

void WriterLoop() {
    for (;;) {
        WriteJob job;
        {
            std::unique_lock lk(g_wmu);
            g_wcv.wait(lk, [] { return !g_wq.empty(); });
            job = std::move(g_wq.front());
            g_wq.pop_front();
        }
        if (job.make) job.data = job.make();
        if (job.data.empty()) continue;
        std::wstring path = g_dir + L"\\" + Wide(job.name), tmp = path + L".tmp";
        HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        DWORD n = 0;
        BOOL ok = WriteFile(h, job.data.data(), DWORD(job.data.size()), &n, nullptr) && n == job.data.size();
        CloseHandle(h);
        if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp.c_str());
    }
}

void Publish(WriteJob job) {
    std::lock_guard lk(g_wmu);
    for (auto& j : g_wq)
        if (j.name == job.name) {  // a newer copy replaces one still waiting
            j = std::move(job);
            return;
        }
    g_wq.push_back(std::move(job));
    g_wcv.notify_one();
}
void Publish(const std::string& name, std::string data) { Publish(WriteJob{name, std::move(data), {}}); }
void PublishLater(const std::string& name, std::function<std::string()> make) {
    Publish(WriteJob{name, {}, std::move(make)});
}

// With everything checked every 2 s, a change (a dig, a falling tree) would log a line every 2 s:
// log the first, then at most one a minute that counts the writes in between.
struct LogEvery {
    double last = -1e9;
    int since = 0;
    // true when a line is due; *skipped is how many writes went unlogged since the last line
    bool Due(double now, int* skipped) {
        ++since;
        if (now - last < 60) return false;
        *skipped = since - 1;
        since = 0;
        last = now;
        return true;
    }
};
std::string Skipped(int n) {
    return n > 0 ? " (written " + std::to_string(n) + " more time" + (n == 1 ? "" : "s") + " since the last line)" : "";
}

// ---- reading the site --------------------------------------------------------------------------

struct Pose {
    double p[3] = {};
    float q[4] = {0, 0, 0, 1};
};

using SaveStateFn = void (*)(std::uintptr_t machine, std::uintptr_t physics, void* out);
std::uintptr_t g_rockHulls = 0;  // the five rock unit hulls (vector<float4>[5]), when found
using BodyPoseFn = void (*)(std::uintptr_t physics, std::uint32_t body, void* out);
BodyPoseFn g_bodyPose = nullptr;  // 0x1402e3a50, when found
std::vector<std::uintptr_t> g_badVtables;

bool InText(std::uintptr_t a) {
    auto b = reinterpret_cast<std::uintptr_t>(g_text.base);
    return a >= b && a < b + g_text.size;
}

bool PlausiblePose(const Pose& p) {
    for (double v : p.p)
        if (!std::isfinite(v) || std::fabs(v) > 1e5) return false;
    float n = p.q[0] * p.q[0] + p.q[1] * p.q[1] + p.q[2] * p.q[2] + p.q[3] * p.q[3];
    return std::isfinite(n) && std::fabs(n - 1.f) < 0.05f;
}

// The machine's own save-state call, into a scratch record: body 0 is where the save puts it.
bool MachinePose(std::uintptr_t g, std::uintptr_t m, Pose* out) {
    auto vt = Rd<std::uintptr_t>(m);
    auto fn = Rd<std::uintptr_t>(vt + kSaveStateSlot);
    if (!InText(fn) || std::find(g_badVtables.begin(), g_badVtables.end(), vt) != g_badVtables.end()) return false;
    alignas(32) std::uint8_t rec[0x400] = {};
    reinterpret_cast<SaveStateFn>(fn)(m, g + kPhysics, rec);
    std::uint64_t tail[3];
    std::memcpy(tail, rec + 0x190, sizeof tail);  // the save record's vector: never written here
    if (tail[0] || tail[1] || tail[2]) {
        g_badVtables.push_back(vt);
        DT_WARN("map: %s's save state wrote past its record; it is left off the map", RdStr(m + kMachineName, 64).c_str());
        return false;
    }
    std::memcpy(out->p, rec, 24);
    std::memcpy(out->q, rec + 0x18, 16);
    return PlausiblePose(*out);
}

std::string MachineName(std::uintptr_t m) { return RdStr(m + kMachineName, 64); }

// Where a Jolt body is now, through the game's own read. False when it is gone or not plausible.
bool BodyPose(std::uintptr_t g, std::uint32_t body, Pose* out) {
    if (!g_bodyPose || body == 0xffffffffu) return false;
    alignas(32) std::uint8_t rec[0x80] = {};
    g_bodyPose(g + kPhysics, body, rec);
    std::memcpy(out->p, rec, 24);
    std::memcpy(out->q, rec + 0x18, 16);
    if (out->p[0] == 0 && out->p[1] == 0 && out->p[2] == 0) return false;
    return PlausiblePose(*out);
}

struct Grid {
    std::uint32_t w = 0, h = 0, bx = 0;
    float cell = 0;
    std::int32_t ox = 0, oz = 0;
    std::uintptr_t s = 0, height = 0, base = 0, slots = 0, pool = 0, edited = 0, mver = 0, gver = 0, want = 0;
    bool Ok() const { return w && h && w < 100000 && h < 100000 && cell > 0.01f && cell < 10 && height && base && slots; }
};

Grid ReadGrid(std::uintptr_t g) {
    Grid r;
    r.w = Rd<std::uint32_t>(g + kGridW);
    r.h = Rd<std::uint32_t>(g + kGridH);
    r.cell = Rd<float>(g + kCellM);
    r.ox = Rd<std::int32_t>(g + kOriginX);
    r.oz = Rd<std::int32_t>(g + kOriginZ);
    r.s = g + kSurface;
    if (Rd<std::uint32_t>(r.s + kSurfW) != r.w) return {};
    r.bx = Rd<std::uint32_t>(r.s + kSurfBlocksX);
    r.height = Rd<std::uintptr_t>(r.s + kSurfHeight);
    r.base = Rd<std::uintptr_t>(r.s + kSurfBase);
    r.slots = Rd<std::uintptr_t>(r.s + kSurfSlots);
    r.pool = Rd<std::uintptr_t>(r.s + kSurfPool);
    r.edited = Rd<std::uintptr_t>(r.s + kSurfEditedBlock);
    r.mver = Rd<std::uintptr_t>(r.s + kSurfMirrorVer);
    r.gver = Rd<std::uintptr_t>(r.s + kSurfGpuVer);
    r.want = Rd<std::uintptr_t>(r.s + kSurfWant);
    return r;
}

struct Cell {
    float base = 0, a = 0, b = 0;
    std::uint32_t bits = 0;
    float layer[4] = {};
    float Total() const { return base + layer[0] + layer[1] + layer[2] + layer[3]; }
    bool Any() const { return layer[0] > 0 || layer[1] > 0 || layer[2] > 0 || layer[3] > 0; }
};
static_assert(sizeof(Cell) == 0x20);

// The top cell of one ground cell and the surface height there, as the game's own accessors work
// them out: the base cell (or its edit), raised by any edited slot of its block that stands taller.
struct Sample {
    float y = 0;
    std::uint8_t mat = 0xff, grass = 0;
};

class GroundReader {
  public:
    explicit GroundReader(const Grid& g) : g_(g) {
        // the edited base cells, all at once
        std::uintptr_t node = Rd<std::uintptr_t>(g.s + kSurfEdits);
        for (int guard = 0; node && guard < 4000000; ++guard) {
            edits_[Rd<std::uint32_t>(node + 0x10)] = node + 0x20;
            node = Rd<std::uintptr_t>(node);
        }
    }

    bool Read(std::uint32_t ix, std::uint32_t iz, Sample* out) {
        std::uint32_t idx = iz * g_.w + ix;
        std::uint32_t blk = (iz >> 5) * g_.bx + (ix >> 5);
        // like the game's accessor, ask for a fresh copy of a block whose mirror is behind
        if (g_.mver && g_.gver && g_.want && Rd<std::uint32_t>(g_.mver + blk * 4ull) < Rd<std::uint32_t>(g_.gver + blk * 4ull)) {
            auto* f = reinterpret_cast<volatile char*>(g_.want + blk);
            char cur = 0;
            if (SafeRead(const_cast<char*>(f), &cur, 1) && !(cur & 1)) _InterlockedOr8(const_cast<char*>(f), 1);
        }
        Cell top{};
        std::uintptr_t baseAt = g_.base + idx * 0x20ull;
        if (g_.edited && Rd<std::uint32_t>(g_.edited + blk * 4ull)) {
            auto it = edits_.find(idx);
            if (it != edits_.end()) baseAt = it->second;
        }
        if (!SafeRead(reinterpret_cast<const void*>(baseAt), &top, sizeof top)) return false;
        float y = Rd<float>(g_.height + idx * 4ull, top.Total());
        Vec sl = RdVec(g_.slots + blk * 0x18ull);
        std::size_t n = sl.Count(4);
        std::uint32_t inBlk = (ix & 31) + (iz & 31) * 32;
        for (std::size_t k = 0; k < n && k < 64; ++k) {
            std::uint32_t slot = Rd<std::uint32_t>(sl.begin + k * 4);
            Cell c{};
            if (!SafeRead(reinterpret_cast<const void*>(g_.pool + (slot * 1024ull + inBlk) * 0x20ull), &c, sizeof c)) continue;
            if (!c.Any()) continue;
            y = std::max(y, c.Total());
            if (top.Total() < c.Total()) top = c;
        }
        out->y = y;
        out->mat = 0xff;
        for (int L = 3; L >= 0; --L)
            if (top.layer[L] > 0) {
                out->mat = std::uint8_t((top.bits >> (8 * L)) & 0x1f);
                break;
            }
        out->grass = (top.bits & 0xe000) ? std::uint8_t(7 - ((top.bits >> 21) & 7)) : 0;
        return true;
    }

    std::size_t Edits() const { return edits_.size(); }

  private:
    Grid g_;
    std::unordered_map<std::uint32_t, std::uintptr_t> edits_;
};

struct Material {
    std::string name;
    std::uint8_t rgb[3] = {150, 130, 105};
    bool noGrass = false;
    bool colourOk = true;  // three floats from 0 to 1
};

std::vector<Material> ReadMaterials(std::uintptr_t g) {
    std::vector<Material> out;
    Vec v = RdVec(g + kMaterials);
    std::size_t n = std::min<std::size_t>(v.Count(kMaterialSize), 32);
    for (std::size_t i = 0; i < n; ++i) {
        std::uintptr_t m = v.begin + i * kMaterialSize;
        Material mat;
        mat.name = RdStr(m, 48);
        for (int c = 0; c < 3; ++c) {
            float f = Rd<float>(m + kMatColour + c * 4, NAN);
            if (!(f >= 0.f && f <= 1.f)) mat.colourOk = false;
            mat.rgb[c] = std::uint8_t(std::clamp(f, 0.f, 1.f) * 255.f + 0.5f);
        }
        mat.noGrass = Rd<std::uint8_t>(m + kMatNoGrass) != 0;
        out.push_back(std::move(mat));
    }
    return out;
}

// ---- probe: what the exporter reads, written to the log (console "map probe") --------------

void Probe(std::uintptr_t g) {
    auto exe = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    DT_INFO("probe: game object %p, machines at +0x%llx, session %p (players at +0x%llx)", (void*)g,
            (unsigned long long)g_machines, (void*)g_session, (unsigned long long)g_players);
    {
        std::lock_guard lk(g_mu);
        std::string note = PartsNote();
        DT_INFO("probe: parts %s", note.empty() ? "all on" : note.c_str() + 2);
    }
    Grid gr = ReadGrid(g);
    DT_INFO("probe: grid %ux%u cells of %.3f m from (%d, %d); %u blocks across; edited cells %s", gr.w, gr.h, gr.cell, gr.ox,
            gr.oz, gr.bx, gr.pool ? "yes" : "none yet");
    DT_INFO("probe: water level %s at %.2f; %llu water edit(s)", Rd<std::uint8_t>(g + kSeaOn) ? "on" : "off",
            Rd<float>(g + kSeaLevel), (unsigned long long)Rd<std::uint64_t>(g + kWaterEditCount));
    auto mats = ReadMaterials(g);
    for (std::size_t i = 0; i < mats.size(); ++i)
        DT_INFO("probe: material %zu '%s' rgb %u %u %u%s", i, mats[i].name.c_str(), mats[i].rgb[0], mats[i].rgb[1],
                mats[i].rgb[2], mats[i].noGrass ? " no-grass" : "");
    if (gr.Ok()) {
        double t0 = NowS();
        GroundReader rd(gr);
        DT_INFO("probe: ground reader: %zu edited cell(s) indexed in %.2f ms", rd.Edits(), (NowS() - t0) * 1000);
        for (std::uint32_t k = 0; k < 9; ++k) {
            std::uint32_t ix = gr.w * (1 + (k % 3)) / 4, iz = gr.h * (1 + (k / 3)) / 4;
            Sample s;
            bool ok = rd.Read(ix, iz, &s);
            double x = (double(ix) + gr.ox + 0.5) * gr.cell, z = (double(iz) + gr.oz + 0.5) * gr.cell;
            DT_INFO("probe: ground at (%.1f, %.1f): %s y %.2f material %u grass %u", x, z, ok ? "ok" : "unreadable", s.y,
                    s.mat, s.grass);
        }
    }
    Vec mv = RdVec(g + g_machines);
    std::size_t nm = mv.Count(8);
    DT_INFO("probe: %zu machine(s); local slot %d", nm, Rd<std::int32_t>(g + kLocalSlot));
    for (std::size_t i = 0; i < nm && i < 64; ++i) {
        auto m = Rd<std::uintptr_t>(mv.begin + i * 8);
        if (!m) continue;
        Pose mp;
        bool ok = PartOn(kPartEntities) && MachinePose(g, m, &mp);
        DT_INFO("probe: machine %zu '%s' save-state +0x%llx stowed %u owner %d driver %u remote %u: %s (%.2f, %.2f, %.2f)", i,
                MachineName(m).c_str(), (unsigned long long)(Rd<std::uintptr_t>(Rd<std::uintptr_t>(m) + kSaveStateSlot) - exe),
                Rd<std::uint8_t>(m + kMachineStowed), Rd<std::int32_t>(Rd<std::uintptr_t>(g + kOwnerSlot) + i * 4),
                Rd<std::uint8_t>(Rd<std::uintptr_t>(g + kDriver) + i), Rd<std::uint8_t>(Rd<std::uintptr_t>(g + kRemote) + i),
                ok ? "pose" : "no pose", mp.p[0], mp.p[1], mp.p[2]);
    }
    Vec tv = RdVec(g + kTrees);
    std::size_t nt = tv.Count(kTreeSize), down = 0;
    for (std::size_t i = 0; i < nt; ++i) down += Rd<std::uint8_t>(tv.begin + i * kTreeSize + kTreeStanding) == 0;
    DT_INFO("probe: %zu tree(s), %zu not standing; %zu rock(s); rock hulls %s", nt, down, RdVec(g + kRocks).Count(kRockSize),
            g_rockHulls ? "found" : "not found");
    // trees: where the record says it stands, and where its body is (the trunk's direction is the
    // body's up); a few standing and the first felled ones
    for (std::size_t i = 0, shownUp = 0, shownDown = 0; i < nt && (shownUp < 2 || shownDown < 6); ++i) {
        std::uintptr_t t = tv.begin + i * kTreeSize;
        bool standing = Rd<std::uint8_t>(t + kTreeStanding) != 0;
        if (standing ? shownUp >= 2 : shownDown >= 6) continue;
        ++(standing ? shownUp : shownDown);
        double p[3] = {Rd<double>(t + kTreePos), Rd<double>(t + kTreePos + 8), Rd<double>(t + kTreePos + 16)};
        float tq[4] = {Rd<float>(t + kTreeTilt), Rd<float>(t + kTreeTilt + 4), Rd<float>(t + kTreeTilt + 8), Rd<float>(t + kTreeTilt + 12)};
        std::uint32_t id = Rd<std::uint32_t>(t + kTreeBody);
        Pose b;
        bool ok = PartOn(kPartObjects) && BodyPose(g, id, &b);
        const float* q = b.q;
        float up[3] = {2 * (q[0] * q[1] - q[3] * q[2]), 1 - 2 * (q[0] * q[0] + q[2] * q[2]), 2 * (q[1] * q[2] + q[3] * q[0])};
        DT_INFO("probe: tree %zu %s: record at (%.2f, %.2f, %.2f) yaw %.3f tilt (%.3f, %.3f, %.3f, %.3f) scale %.3f; body %08x %s "
                "(%.2f, %.2f, %.2f) rotation (%.3f, %.3f, %.3f, %.3f), up (%.2f, %.2f, %.2f)",
                i, standing ? "standing" : "felled", p[0], p[1], p[2], Rd<float>(t + kTreeYaw), tq[0], tq[1], tq[2], tq[3],
                Rd<float>(t + kTreeScale), id, ok ? "at" : "unreadable", b.p[0], b.p[1], b.p[2], q[0], q[1], q[2], q[3], up[0],
                up[1], up[2]);
    }
    {
        Vec bv = RdVec(g + kBodies);
        std::size_t nb = bv.Count(kBodySize), live = 0, own = 0;
        for (std::size_t i = 0; i < nb && i < 200000; ++i) {
            std::uintptr_t r = bv.begin + i * kBodySize;
            Pose b;
            live += PartOn(kPartObjects) && BodyPose(g, Rd<std::uint32_t>(r), &b);
            own += RdVec(r + kBodyOwnPoints).Count(16) != 0;
        }
        DT_INFO("probe: rock bodies: %zu record(s), %zu with a body that reads, %zu with their own points; body reader %s", nb,
                live, own, g_bodyPose ? "found" : "not found");
        for (std::size_t i = 0; i < nb && i < 3; ++i) {
            std::uintptr_t r = bv.begin + i * kBodySize;
            Pose b;
            bool ok = PartOn(kPartObjects) && BodyPose(g, Rd<std::uint32_t>(r), &b);
            DT_INFO("probe: rock body %zu: %08x variant %u half (%.3f, %.3f, %.3f) made at (%.2f, %.2f, %.2f), %s (%.2f, %.2f, %.2f)", i,
                    Rd<std::uint32_t>(r), Rd<std::uint32_t>(r + kBodyVariant), Rd<float>(r + kBodyHalf), Rd<float>(r + kBodyHalf + 4),
                    Rd<float>(r + kBodyHalf + 8), Rd<double>(r + 0x40), Rd<double>(r + 0x48), Rd<double>(r + 0x50),
                    ok ? "now at" : "unreadable", b.p[0], b.p[1], b.p[2]);
        }
    }
    if (g_session && g_sessionGame == g) {
        Vec pv = RdVec(g_session + g_players);
        for (std::size_t i = 0; i < pv.Count(8) && i < 16; ++i) {
            auto p = Rd<std::uintptr_t>(pv.begin + i * 8);
            DT_INFO("probe: player %zu: slot %d name '%s'", i, Rd<std::int32_t>(p + 8), RdStr(p + 0x70, 64).c_str());
        }
    }
    DT_INFO("probe: done");
}

// ---- export ----------------------------------------------------------------------------------

double g_lastEntities = -1e9, g_lastGroundStart = -1e9, g_lastObjects = -1e9;
// The game-thread time of the last pass of each kind, for the console's `map`.
std::atomic<float> g_msEntities{0}, g_msObjects{0}, g_msGround{0};
std::uint64_t g_lastGroundHash = 0, g_lastObjectsHash = 0;  // the ground's without its water
// The water of the last ground written; a cell must move this many 5 cm steps to count as a change.
std::vector<std::uint8_t> g_pubWater;
constexpr int kWaterSteps = 3;
// The session pump can run more than once a frame, so the ground rows wait this long after the
// last batch: at most ~2 ms of rows in any 8 ms.
constexpr double kRowsGapS = 0.008;
double g_lastRowsEnd = -1e9;

std::uint64_t Fnv(const void* p, std::size_t n, std::uint64_t h = 1469598103934665603ull) {
    for (auto c = static_cast<const unsigned char*>(p); n--; ++c) h = (h ^ *c) * 1099511628211ull;
    return h;
}
std::uint64_t Fnv(const std::string& s) { return Fnv(s.data(), s.size()); }

struct GroundPass {
    bool active = false;
    Grid g;
    std::unique_ptr<GroundReader> rd;
    std::uint32_t step = 4, w = 0, h = 0, row = 0;
    std::vector<float> y;
    std::vector<std::uint8_t> mat, grass;
    std::vector<float> water;
    std::unordered_map<std::uint32_t, float> waterEdits;
    std::uintptr_t waterArr = 0;
    bool sea = false;
    float seaLevel = 0;
    std::vector<Material> mats;
    double started = 0, spent = 0, setup = 0;
} g_pass;

void StartGround(std::uintptr_t game) {
    auto& p = g_pass;
    p = GroundPass{};
    double t0 = NowS();
    if (!PartOn(kPartGround)) return;
    p.g = ReadGrid(game);
    if (!PartCheck(kPartGround, p.g.Ok() && p.g.bx == (p.g.w + 31) / 32,
                   "the ground grid does not read as one (the surface's width or blocks disagree)")) {
        p = GroundPass{};
        return;
    }
    double want = std::max(0.25, Cfg().mapGroundCellM);
    p.step = std::max<std::uint32_t>(1, std::uint32_t(std::lround(want / p.g.cell)));
    while (std::uint64_t((p.g.w + p.step - 1) / p.step) * ((p.g.h + p.step - 1) / p.step) > 1200000) ++p.step;
    p.w = (p.g.w + p.step - 1) / p.step;
    p.h = (p.g.h + p.step - 1) / p.step;
    p.y.assign(std::size_t(p.w) * p.h, NAN);
    p.mat.assign(p.y.size(), 0xff);
    p.grass.assign(p.y.size(), 0);
    p.water.assign(p.y.size(), 0);
    p.rd = std::make_unique<GroundReader>(p.g);
    p.waterArr = Rd<std::uintptr_t>(game + kWaterDepth);
    std::uintptr_t node = Rd<std::uintptr_t>(game + kWaterEdits);
    for (int guard = 0; node && guard < 4000000; ++guard) {
        p.waterEdits[Rd<std::uint32_t>(node + 8)] = Rd<float>(node + 0xc);
        node = Rd<std::uintptr_t>(node);
    }
    p.sea = Rd<std::uint8_t>(game + kSeaOn) != 0;
    p.seaLevel = Rd<float>(game + kSeaLevel);
    p.mats = ReadMaterials(game);
    bool matsOk = !p.mats.empty() && Fits(RdVec(game + kMaterials), kMaterialSize, 64);
    for (const auto& m : p.mats) matsOk = matsOk && PlausibleName(m.name) && m.colourOk;
    if (!PartCheck(kPartGround, matsOk, "the materials do not read (names or colours)")) {
        p = GroundPass{};
        return;
    }
    p.active = true;
    p.started = t0;
    p.spent = p.setup = NowS() - t0;  // the setup (indexing the edited cells) counts toward the pass
    g_lastRowsEnd = NowS();           // and the rows start a frame later
}

std::string EncodeGround() {
    auto& p = g_pass;
    float lo = INFINITY, hi = -INFINITY;
    for (float v : p.y)
        if (std::isfinite(v)) lo = std::min(lo, v), hi = std::max(hi, v);
    if (!std::isfinite(lo)) lo = hi = 0;
    float scale = std::max(0.01f, (hi - lo) / 65000.f);  // centimetres unless the relief is over 650 m
    const float wscale = 0.05f;
    std::string out = "DTMAPG";
    auto put = [&](const void* d, std::size_t n) { out.append(static_cast<const char*>(d), n); };
    std::uint16_t ver = 1;
    put(&ver, 2);
    std::uint32_t wh[2] = {p.w, p.h};
    put(wh, 8);
    float step = float(p.step) * p.g.cell;
    float hdr[6] = {(p.g.ox + 0.5f + float(p.step / 2)) * p.g.cell, (p.g.oz + 0.5f + float(p.step / 2)) * p.g.cell, step,
                    lo + 32767.f * scale, scale, wscale};
    put(hdr, sizeof hdr);
    std::uint32_t nm = std::uint32_t(p.mats.size());
    put(&nm, 4);
    for (auto& m : p.mats) {
        std::uint8_t len = std::uint8_t(std::min<std::size_t>(m.name.size(), 48));
        put(&len, 1);
        put(m.name.data(), len);
        put(m.rgb, 3);
    }
    while (out.size() % 4) out.push_back('\0');
    std::vector<std::int16_t> hq(p.y.size());
    for (std::size_t i = 0; i < p.y.size(); ++i)
        hq[i] = std::isfinite(p.y[i]) ? std::int16_t(std::clamp(std::lround((p.y[i] - (lo + 32767.f * scale)) / scale), -32767L, 32767L))
                                      : std::int16_t(-32768);
    put(hq.data(), hq.size() * 2);
    std::vector<std::uint8_t> mg(p.y.size());
    for (std::size_t i = 0; i < mg.size(); ++i) {
        std::uint8_t m = p.mat[i] == 0xff ? 31 : std::uint8_t(p.mat[i] & 31);
        std::uint8_t gr = p.grass[i];
        if (p.mat[i] < p.mats.size() && p.mats[p.mat[i]].noGrass) gr = 0;
        mg[i] = std::uint8_t(m | (gr << 5));
    }
    put(mg.data(), mg.size());
    std::vector<std::uint8_t> wq(p.y.size());
    for (std::size_t i = 0; i < wq.size(); ++i) wq[i] = std::uint8_t(std::clamp(std::lround(p.water[i] / wscale), 0L, 255L));
    put(wq.data(), wq.size());
    return out;
}

void GroundRows() {
    auto& p = g_pass;
    double t0 = NowS();
    if (t0 - g_lastRowsEnd < kRowsGapS) return;
    while (p.row < p.h) {
        std::uint32_t iz = std::min(p.g.h - 1, p.row * p.step + p.step / 2);
        for (std::uint32_t i = 0; i < p.w; ++i) {
            std::uint32_t ix = std::min(p.g.w - 1, i * p.step + p.step / 2);
            Sample s;
            std::size_t k = std::size_t(p.row) * p.w + i;
            if (!p.rd->Read(ix, iz, &s)) continue;
            p.y[k] = s.y;
            p.mat[k] = s.mat;
            p.grass[k] = s.grass;
            std::uint32_t idx = iz * p.g.w + ix;
            float wd = p.waterArr ? Rd<float>(p.waterArr + idx * 4ull) : 0.f;
            auto it = p.waterEdits.find(idx);
            if (it != p.waterEdits.end()) wd = it->second;
            if (!std::isfinite(wd) || wd < 0.02f) wd = 0;
            if (p.sea && s.y < p.seaLevel) wd = std::max(wd, p.seaLevel - s.y);
            p.water[k] = wd;
        }
        ++p.row;
        if (NowS() - t0 > 0.002) break;  // at most ~2 ms a tick
    }
    p.spent += NowS() - t0;
    g_lastRowsEnd = NowS();
    if (p.row < p.h) return;
    p.active = false;
    double t1 = NowS();
    std::string data = EncodeGround();
    // The water ends the file, one byte a cell. Water that only ripples (a pond the game keeps
    // settling moves a few cells by a step of 5 cm back and forth) is not a change: rewriting the
    // file for it would send the whole ground to every open page every few seconds.
    std::size_t n = p.y.size();
    std::uint64_t h = Fnv(data.data(), data.size() - n);
    auto* wq = reinterpret_cast<const std::uint8_t*>(data.data() + data.size() - n);
    bool changed = h != g_lastGroundHash || g_pubWater.size() != n;
    for (std::size_t i = 0; !changed && i < n; ++i) changed = std::abs(int(wq[i]) - int(g_pubWater[i])) >= kWaterSteps;
    g_msGround = float((p.spent + NowS() - t1) * 1000);
    if (changed) {
        g_lastGroundHash = h;
        g_pubWater.assign(wq, wq + n);
        Publish("ground.bin", std::move(data));
        static LogEvery every;
        int skipped = 0;
        if (every.Due(NowS(), &skipped))
            DT_INFO("map: ground %ux%u at %.2f m, %.1f ms (%.1f of it setting up) over %.1f s%s", p.w, p.h, p.step * p.g.cell,
                    p.spent * 1000, p.setup * 1000, NowS() - p.started, Skipped(skipped).c_str());
    }
    p.rd.reset();
}

std::string g_siteName;

void Entities(std::uintptr_t g) {
    if (!PartOn(kPartEntities)) return;
    Vec mv = RdVec(g + g_machines);
    std::size_t nm = std::min<std::size_t>(mv.Count(8), 4096);
    auto ownerArr = Rd<std::uintptr_t>(g + kOwnerSlot);
    auto driverArr = Rd<std::uintptr_t>(g + kDriver);
    auto remoteArr = Rd<std::uintptr_t>(g + kRemote);
    int local = Rd<std::int32_t>(g + kLocalSlot);
    {
        bool ok = local >= 0 && local < 64 && (nm == 0 || (ownerArr && driverArr && remoteArr));
        for (std::size_t i = 0; ok && i < nm && i < 16; ++i) {
            auto m = Rd<std::uintptr_t>(mv.begin + i * 8);
            ok = !m || PlausibleName(MachineName(m));
        }
        if (!PartCheck(kPartEntities, ok, "the machines do not read (names, seats or the server's slot)")) return;
    }
    // names by slot, from the session
    std::unordered_map<int, std::string> names;
    if (g_session && g_sessionGame == g) {
        Vec pv = RdVec(g_session + g_players);
        for (std::size_t i = 0; i < pv.Count(8) && i < 32; ++i) {
            auto p = Rd<std::uintptr_t>(pv.begin + i * 8);
            int slot = Rd<std::int32_t>(p + 8, -1);
            if (slot >= 0 && slot < 64) names[slot] = RdStr(p + 0x70, 64);
        }
    }
    std::string ms, ps;
    // slot -> the machine they are in. A remote player's machine is run by their slot (owner slot and
    // remote flag, as their walker is); the driver byte stays 0 for them. Only a stowed walker is
    // looked up here, so a machine still marked with a slot after they got out names nobody.
    std::unordered_map<int, std::size_t> drives;
    for (std::size_t i = 0; i < nm; ++i) {
        auto m = Rd<std::uintptr_t>(mv.begin + i * 8);
        if (!m || MachineName(m).rfind("walker", 0) == 0) continue;
        std::uint8_t d = driverArr ? Rd<std::uint8_t>(driverArr + i) : 0;
        int owner = ownerArr ? Rd<std::int32_t>(ownerArr + i * 4, -1) : -1;
        if (d > 0 && d < 0xff) drives[d - 1] = i;
        else if (remoteArr && Rd<std::uint8_t>(remoteArr + i) && owner >= 0 && owner != local) drives.emplace(owner, i);
    }
    for (std::size_t i = 0; i < nm; ++i) {
        auto m = Rd<std::uintptr_t>(mv.begin + i * 8);
        if (!m) continue;
        std::string kind = MachineName(m);
        Pose pose;
        if (!MachinePose(g, m, &pose)) continue;
        if (kind.rfind("walker", 0) == 0) {
            int slot = ownerArr ? Rd<std::int32_t>(ownerArr + i * 4, -1) : -1;
            if (slot < 0 || slot == local) continue;  // the server's own figure, or nobody's
            bool stowed = Rd<std::uint8_t>(m + kMachineStowed) != 0;
            auto dr = drives.find(slot);
            if (stowed && dr == drives.end()) continue;  // not in the site (yet)
            double yaw = std::atan2(2.0 * (pose.q[3] * pose.q[1] + pose.q[0] * pose.q[2]),
                                    1.0 - 2.0 * (pose.q[1] * pose.q[1] + pose.q[0] * pose.q[0]));
            if (!ps.empty()) ps += ',';
            auto nmIt = names.find(slot);
            ps += "{\"slot\":" + std::to_string(slot) + ",\"name\":" +
                  (nmIt != names.end() && !nmIt->second.empty() ? "\"" + JsonEscape(nmIt->second) + "\"" : std::string("null")) +
                  ",\"p\":[" + Num(pose.p[0]) + "," + Num(pose.p[1]) + "," + Num(pose.p[2]) + "],\"yaw\":" + Num(yaw, 3);
            if (stowed && dr != drives.end()) ps += ",\"in\":" + std::to_string(dr->second);
            ps += "}";
            continue;
        }
        if (!ms.empty()) ms += ',';
        ms += "{\"id\":" + std::to_string(i) + ",\"kind\":\"" + JsonEscape(kind) + "\",\"p\":[" + Num(pose.p[0]) + "," +
              Num(pose.p[1]) + "," + Num(pose.p[2]) + "],\"q\":[" + Num(pose.q[0], 4) + "," + Num(pose.q[1], 4) + "," +
              Num(pose.q[2], 4) + "," + Num(pose.q[3], 4) + "]}";
    }
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    double unix = (double((std::uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) - 116444736000000000.0) / 1e7;
    std::string site = QuerySite();
    site = site.substr(0, site.find(", "));  // "flower_hill, 1 player"
    Publish("entities.json", "{\"v\":1,\"site\":\"" + JsonEscape(site) + "\",\"t\":" + Num(unix, 1) +
                                 ",\"machines\":[" + ms + "],\"players\":[" + ps + "]}");
}

std::uint32_t RockVariant(std::uintptr_t r) {
    auto v = Rd<std::int32_t>(r + kRockVariant);
    if (v >= 0) return std::uint32_t(v) % kRockVariants;
    // the game's pick (0x140cb8d80): a hash of the bits of x and z
    std::uint32_t h = Rd<std::uint32_t>(r) * 0x9e3779b9u ^ Rd<std::uint32_t>(r + 4);
    h = (h >> 16 ^ h) * 0x7feb352du;
    h = (h ^ h >> 15) * 0x846ca68bu;
    return (h ^ h >> 16) % kRockVariants;
}

// The unit hulls, as JSON arrays of x,y,z; empty when they are not there or do not look right.
std::string RockShapes() {
    if (!g_rockHulls || !Rd<std::uint8_t>(g_rockHulls - 8)) return {};
    std::string out;
    for (int v = 0; v < kRockVariants; ++v) {
        Vec pv = RdVec(g_rockHulls + v * 0x18);
        std::size_t n = pv.Count(16);
        if (n < 4 || n > 512) return {};
        std::string pts;
        for (std::size_t i = 0; i < n; ++i) {
            float f[3];
            if (!SafeRead(reinterpret_cast<const void*>(pv.begin + i * 16), f, sizeof f)) return {};
            for (float c : f)
                if (!std::isfinite(c) || std::fabs(c) > 2.f) return {};
            pts += std::string(i ? "," : "") + Num(f[0], 3) + "," + Num(f[1], 3) + "," + Num(f[2], 3);
        }
        out += std::string(v ? "," : "") + "[" + pts + "]";
    }
    return out;
}

// What Objects reads, before it is turned into text. Plain values with no padding, so the lists can
// be hashed as bytes: formatting Flower Hill's ~1600 records takes about 3.5 ms, so it is done only
// when they change, and on the writer thread. Positions and rotations are rounded to what the file
// carries first, so a body settling by a hair is not a change.
struct TreeRec {
    std::uint32_t species, variant;
    double p[3];
    float yaw, scale, q[4];
    std::uint32_t standing, posed;  // posed: p and q come from the felled tree's body, q in place of the tilt
    float from, to;                 // the part of the tree it is
};
struct RockRec {
    std::uint32_t variant;
    float x, y, z, q[4], half[3];
};
// A piece with its own hull points, in metres (from blasting or splitting).
struct PieceRec {
    float x, y, z, q[4];
    std::uint32_t n;
    float pts[kMaxOwnPoints * 3];
};
static_assert(sizeof(TreeRec) == 72 && sizeof(RockRec) == 44 && sizeof(PieceRec) == 4 * (8 + kMaxOwnPoints * 3),
              "no padding: the records are hashed as bytes");

struct ObjectsRead {
    std::string species, shapes;
    std::vector<TreeRec> trees;
    std::vector<RockRec> rocks;
    std::vector<PieceRec> pieces;
    bool fromBodies = false;
};
std::string ObjectsText(const ObjectsRead& o, double readMs);

double Round(double v, double step) { return std::round(v / step) * step; }
void RoundPose(Pose* p) {
    for (double& v : p->p) v = Round(v, 0.01);
    for (float& v : p->q) v = float(Round(v, 0.001));
}
bool PlausibleHalf(const float h[3]) {
    for (int k = 0; k < 3; ++k)
        if (!std::isfinite(h[k]) || h[k] <= 0 || h[k] > 50) return false;
    return true;
}

// The rocks where their bodies are. False, with nothing added, when the body list does not look right.
bool RocksFromBodies(std::uintptr_t g, ObjectsRead* o) {
    if (!g_bodyPose) return false;
    Vec bv = RdVec(g + kBodies);
    std::size_t n = bv.Count(kBodySize);
    if (!n || n > 200000) return false;
    for (std::size_t i = 0; i < n; ++i) {
        std::uintptr_t r = bv.begin + i * kBodySize;
        Pose pose;
        if (!BodyPose(g, Rd<std::uint32_t>(r), &pose)) continue;  // no body, or not yet
        RoundPose(&pose);
        Vec own = RdVec(r + kBodyOwnPoints);
        std::size_t np = std::min(own.Count(16), kMaxOwnPoints);
        if (np >= 4) {
            PieceRec pc{};
            pc.x = float(pose.p[0]), pc.y = float(pose.p[1]), pc.z = float(pose.p[2]);
            std::memcpy(pc.q, pose.q, sizeof pc.q);
            for (std::size_t k = 0; k < np; ++k) {
                float f[3];
                if (!SafeRead(reinterpret_cast<const void*>(own.begin + k * 16), f, sizeof f)) break;
                bool ok = true;
                for (float c : f) ok = ok && std::isfinite(c) && std::fabs(c) < 50;
                if (!ok) break;
                for (int c = 0; c < 3; ++c) pc.pts[pc.n * 3 + c] = float(Round(f[c], 0.001));
                ++pc.n;
            }
            if (pc.n >= 4) o->pieces.push_back(pc);
            continue;
        }
        RockRec rec{};
        if (!SafeRead(reinterpret_cast<const void*>(r + kBodyHalf), rec.half, sizeof rec.half) || !PlausibleHalf(rec.half))
            continue;
        rec.variant = Rd<std::uint32_t>(r + kBodyVariant) % kRockVariants;
        rec.x = float(pose.p[0]), rec.y = float(pose.p[1]), rec.z = float(pose.p[2]);
        std::memcpy(rec.q, pose.q, sizeof rec.q);
        o->rocks.push_back(rec);
    }
    if (o->rocks.empty() && o->pieces.empty()) return false;  // a list with no readable bodies is not this list
    o->fromBodies = true;
    return true;
}

// The rocks where the site put them: the fallback when the bodies cannot be read.
void RocksFromList(std::uintptr_t g, ObjectsRead* o) {
    Vec rv = RdVec(g + kRocks);
    std::size_t nr = std::min<std::size_t>(rv.Count(kRockSize), 200000);
    o->rocks.reserve(nr);
    Grid gr = ReadGrid(g);
    std::unique_ptr<GroundReader> ground;
    if (gr.Ok()) ground = std::make_unique<GroundReader>(gr);
    for (std::size_t i = 0; i < nr; ++i) {
        std::uintptr_t r = rv.begin + i * kRockSize;
        RockRec rec{};
        float f[2];
        if (!SafeRead(reinterpret_cast<const void*>(r), f, sizeof f) || !SafeRead(reinterpret_cast<const void*>(r + kRockQuat), rec.q, sizeof rec.q) ||
            !SafeRead(reinterpret_cast<const void*>(r + kRockHalf), rec.half, sizeof rec.half))
            continue;
        if (!std::isfinite(f[0]) || !std::isfinite(f[1])) continue;
        float y = Rd<float>(r + kRockY);
        if (!std::isfinite(y)) {
            // on the ground: ground + sink + half height
            if (!ground) continue;
            Sample s;
            long ix = std::lround(std::floor(f[0] / gr.cell)) - gr.ox, iz = std::lround(std::floor(f[1] / gr.cell)) - gr.oz;
            if (ix < 0 || iz < 0 || ix >= long(gr.w) || iz >= long(gr.h) || !ground->Read(std::uint32_t(ix), std::uint32_t(iz), &s))
                continue;
            y = s.y + Rd<float>(r + kRockSink) + rec.half[1];
        }
        rec.variant = RockVariant(r);
        rec.x = f[0];
        rec.y = y;
        rec.z = f[1];
        o->rocks.push_back(rec);
    }
}

// What the trees-and-rocks pass reads, checked before it reads it: whole records, species with
// names, and trees that name a species and stand or lie.
bool ObjectsPlausible(std::uintptr_t g, std::string* why) {
    Vec sv = RdVec(g + kSpecies), tv = RdVec(g + kTrees);
    if (!Fits(sv, kSpeciesSize, 64) || !Fits(tv, kTreeSize, 500000) || !Fits(RdVec(g + kRocks), kRockSize, 500000) ||
        !Fits(RdVec(g + kBodies), kBodySize, 500000)) {
        *why = "the tree, species, rock or rock body lists are not whole records";
        return false;
    }
    std::size_t ns = sv.Count(kSpeciesSize), nt = tv.Count(kTreeSize);
    for (std::size_t i = 0; i < ns; ++i)
        if (!PlausibleName(RdStr(sv.begin + i * kSpeciesSize, 40))) {
            *why = "the tree species' names do not read";
            return false;
        }
    for (std::size_t i = 0; i < nt && i < 64; ++i) {
        std::uintptr_t t = tv.begin + i * kTreeSize;
        if (Rd<std::uint32_t>(t, ~0u) >= ns || Rd<std::uint8_t>(t + kTreeStanding, 0xff) > 1) {
            *why = "the trees do not read (species or standing)";
            return false;
        }
    }
    return true;
}

void Objects(std::uintptr_t g) {
    if (!PartOn(kPartObjects)) return;
    std::string why;
    if (!PartCheck(kPartObjects, ObjectsPlausible(g, &why), why)) return;
    double t0 = NowS();
    ObjectsRead o;
    Vec sv = RdVec(g + kSpecies);
    std::vector<float> bodyUp;  // per species: how far up the trunk a scale-1 tree's body sits
    for (std::size_t i = 0; i < sv.Count(kSpeciesSize) && i < 64; ++i) {
        std::uintptr_t sp = sv.begin + i * kSpeciesSize;
        o.species += std::string(i ? "," : "") + "\"" + JsonEscape(RdStr(sp, 40)) + "\"";
        float h = Rd<float>(sp + kSpeciesHeight), rd = Rd<float>(sp + kSpeciesRootDepth);
        bodyUp.push_back(std::isfinite(h) && std::isfinite(rd) && h > 0 && h < 200 && rd >= 0 && rd < h ? (h - rd) / 2 : NAN);
    }
    Vec tv = RdVec(g + kTrees);
    std::size_t nt = std::min<std::size_t>(tv.Count(kTreeSize), 200000);
    o.trees.reserve(nt);
    for (std::size_t i = 0; i < nt; ++i) {
        std::uintptr_t t = tv.begin + i * kTreeSize;
        TreeRec rec{};
        if (!SafeRead(reinterpret_cast<const void*>(t + kTreePos), rec.p, sizeof rec.p) ||
            !SafeRead(reinterpret_cast<const void*>(t + kTreeTilt), rec.q, sizeof rec.q))
            continue;
        if (!std::isfinite(rec.p[0]) || !std::isfinite(rec.p[1]) || !std::isfinite(rec.p[2])) continue;
        rec.species = Rd<std::uint32_t>(t);
        rec.variant = Rd<std::uint32_t>(t + kTreeVariant);
        rec.yaw = float(Round(Rd<float>(t + kTreeYaw), 0.001));
        rec.scale = float(Round(Rd<float>(t + kTreeScale), 0.001));
        rec.standing = Rd<std::uint8_t>(t + kTreeStanding) ? 1 : 0;
        rec.from = Rd<float>(t + kTreeSpan), rec.to = Rd<float>(t + kTreeSpan + 4);
        if (!(rec.from >= 0 && rec.from < rec.to && rec.to <= 1)) rec.from = 0, rec.to = 1;
        rec.from = float(Round(rec.from, 0.001)), rec.to = float(Round(rec.to, 0.001));
        float up = rec.species < bodyUp.size() ? bodyUp[rec.species] * Rd<float>(t + kTreeScale) : NAN;
        Pose body;
        if (!rec.standing && std::isfinite(up) && BodyPose(g, Rd<std::uint32_t>(t + kTreeBody), &body)) {
            // a felled tree or piece lies where its body is: its base is the body less the offset up its trunk
            const float* q = body.q;
            double dir[3] = {2.0 * (q[0] * q[1] - q[3] * q[2]), 1.0 - 2.0 * (q[0] * q[0] + q[2] * q[2]),
                             2.0 * (q[1] * q[2] + q[3] * q[0])};
            for (int k = 0; k < 3; ++k) body.p[k] -= dir[k] * up;
            RoundPose(&body);
            std::memcpy(rec.p, body.p, sizeof rec.p);
            std::memcpy(rec.q, body.q, sizeof rec.q);
            rec.posed = 1;
        } else {
            for (double& v : rec.p) v = Round(v, 0.01);
            for (float& v : rec.q) v = float(Round(v, 0.001));
        }
        o.trees.push_back(rec);
    }
    if (!RocksFromBodies(g, &o)) RocksFromList(g, &o);
    o.shapes = RockShapes();
    std::uint64_t h = Fnv(o.species);
    h = Fnv(o.shapes.data(), o.shapes.size(), h);
    h = Fnv(o.trees.data(), o.trees.size() * sizeof(TreeRec), h ^ o.trees.size());
    h = Fnv(o.rocks.data(), o.rocks.size() * sizeof(RockRec), h ^ o.rocks.size());
    h = Fnv(o.pieces.data(), o.pieces.size() * sizeof(PieceRec), h ^ o.pieces.size());
    if (h == g_lastObjectsHash) return;
    g_lastObjectsHash = h;
    double read = (NowS() - t0) * 1000;
    PublishLater("objects.json", [o = std::move(o), read] { return ObjectsText(o, read); });
}

// objects.json from what Objects read; runs on the writer thread.
std::string ObjectsText(const ObjectsRead& o, double readMs) {
    double t0 = NowS();
    // trees: [species, variant, x, y, z, yaw, scale, standing, qx, qy, qz, qw, posed, from, to]: the base,
    // the yaw (about the trunk) and q, the tilt (or, posed, the felled tree's rotation from its body, which
    // takes the tilt's place); from and to, the part of the tree it is (0, 1: all of it)
    std::string data = "{\"v\":1,\"trees\":{\"species\":[" + o.species + "],\"list\":[";
    data.reserve(o.trees.size() * 96 + o.rocks.size() * 70 + o.pieces.size() * 400 + o.shapes.size() + 256);
    for (std::size_t i = 0; i < o.trees.size(); ++i) {
        const TreeRec& t = o.trees[i];
        data += std::string(i ? ",[" : "[") + std::to_string(t.species) + "," + std::to_string(t.variant) + "," + Num(t.p[0]) +
                "," + Num(t.p[1]) + "," + Num(t.p[2]) + "," + Num(t.yaw, 3) + "," + Num(t.scale, 3) + "," +
                (t.standing ? "1" : "0") + "," + Num(t.q[0], 3) + "," + Num(t.q[1], 3) + "," + Num(t.q[2], 3) + "," +
                Num(t.q[3], 3) + "," + (t.posed ? "1" : "0") + "," + Num(t.from, 3) + "," + Num(t.to, 3) + "]";
    }
    // rocks: [variant, x, y, z, qx, qy, qz, qw, half x, half y, half z]; pieces: [x, y, z, qx, qy, qz, qw,
    // [their own hull points in metres, x, y, z, ...]]
    data += "]},\"rocks\":{\"from\":\"" + std::string(o.fromBodies ? "bodies" : "site") + "\",\"shapes\":[" + o.shapes +
            "],\"list\":[";
    for (std::size_t i = 0; i < o.rocks.size(); ++i) {
        const RockRec& r = o.rocks[i];
        data += std::string(i ? ",[" : "[") + std::to_string(r.variant) + "," + Num(r.x) + "," + Num(r.y) + "," + Num(r.z) +
                "," + Num(r.q[0], 3) + "," + Num(r.q[1], 3) + "," + Num(r.q[2], 3) + "," + Num(r.q[3], 3) + "," +
                Num(r.half[0], 3) + "," + Num(r.half[1], 3) + "," + Num(r.half[2], 3) + "]";
    }
    data += "],\"pieces\":[";
    for (std::size_t i = 0; i < o.pieces.size(); ++i) {
        const PieceRec& pc = o.pieces[i];
        data += std::string(i ? ",[" : "[") + Num(pc.x) + "," + Num(pc.y) + "," + Num(pc.z) + "," + Num(pc.q[0], 3) + "," +
                Num(pc.q[1], 3) + "," + Num(pc.q[2], 3) + "," + Num(pc.q[3], 3) + ",[";
        for (std::uint32_t k = 0; k < pc.n * 3; ++k) data += std::string(k ? "," : "") + Num(pc.pts[k], 3);
        data += "]]";
    }
    data += "]}}";
    static LogEvery every;  // only the writer thread gets here
    int skipped = 0;
    if (every.Due(NowS(), &skipped))
        DT_INFO("map: objects: %zu tree(s), %zu rock(s) and %zu piece(s) from %s, %zu bytes; read in %.1f ms on the game "
                "thread, text made in %.1f ms on the writer's%s",
                o.trees.size(), o.rocks.size(), o.pieces.size(), o.fromBodies ? "their bodies" : "the site's list",
                data.size(), readMs, (NowS() - t0) * 1000, Skipped(skipped).c_str());
    return data;
}

void OnTick(std::uintptr_t game) {
    if (!game) return;
    if (g_probe.exchange(false)) Probe(game);
    if (!Cfg().mapEnabled) return;
    double now = NowS();
    bool force = g_now.exchange(false);
    if (force || now - g_lastEntities >= Cfg().mapIntervalS) {
        g_lastEntities = now;
        Entities(game);
        g_msEntities = float((NowS() - now) * 1000);
    }
    // Trees and rocks wait for a tick without ground rows, so the two passes never share a tick.
    if ((force || now - g_lastObjects >= Cfg().mapGroundIntervalS) && (force || !g_pass.active)) {
        g_lastObjects = now;
        double t0 = NowS();
        Objects(game);
        g_msObjects = float((NowS() - t0) * 1000);
    }
    if (g_pass.active) {
        GroundRows();
    } else if (force || now - g_lastGroundStart >= Cfg().mapGroundIntervalS) {
        g_lastGroundStart = now;
        StartGround(game);
    }
}

}  // namespace

namespace {

bool g_installed = false;  // the signatures were found and the pump is hooked (only ever once)
std::string g_dirUtf8;

// Reads every located field's value out of the game's code (worldmap_locators.inc). A field's
// locators must agree; a field none of them finds keeps its written value only in the build it was
// written for. The parts that need a field that is not found stay off until the next start.
void LocateFields() {
    double t0 = NowS();
    int build = Cfg().buildId, located = 0, kept = 0;
    std::string moved, missing[3];
    for (const auto& f : kMapFields) {
        std::vector<std::int64_t> vals;
        for (const auto& l : f.locs) {
            if (!l.sig) continue;
            auto pat = aob::ParsePattern(l.sig);
            if (!pat) continue;
            auto hits = aob::FindAll(g_text, *pat, 2);
            if (hits.size() != 1) continue;
            std::int32_t v4 = 0;
            std::memcpy(&v4, hits[0] + l.at, 4);
            vals.push_back(l.size == 1 ? std::int64_t(std::int8_t(hits[0][l.at])) : std::int64_t(v4));
        }
        bool agree = !vals.empty() && vals[0] > 0 && std::all_of(vals.begin(), vals.end(), [&](auto v) { return v == vals[0]; });
        if (agree) {
            if (*f.value != std::uintptr_t(vals[0])) {
                char b[64];
                std::snprintf(b, sizeof b, "%s%s 0x%llx", moved.empty() ? "" : ", ", f.name, (unsigned long long)vals[0]);
                moved += b;
            }
            *f.value = std::uintptr_t(vals[0]);
            ++located;
        } else if (vals.empty() && build == kWrittenForBuild) {
            ++kept;
        } else {
            for (int i = 0; i < 3; ++i)
                if (f.parts & (1u << i)) missing[i] += std::string(missing[i].empty() ? "" : ", ") + f.name;
        }
    }
    kWaterEdits = kWaterEditCount - 8;  // the edits' hash map: first node, then the count
    unsigned off = 0;
    for (int i = 0; i < 3; ++i) {
        if (missing[i].empty()) continue;
        off |= 1u << i;
        std::string why = "not found in game build " + std::to_string(build) + ": " + missing[i] +
                          " (docs/runbook.md, \"After a game update\")";
        {
            std::lock_guard lk(g_mu);
            g_partWhy[i] = why;
        }
        DT_ERROR("map: %s off: %s", kPartNames[i], why.c_str());
    }
    g_partsMissing = off;
    DT_INFO("map: located %d of %zu offsets in %.0f ms%s%s", located, std::size(kMapFields), (NowS() - t0) * 1000,
            kept ? (", " + std::to_string(kept) + " kept as written for this build").c_str() : "",
            moved.empty() ? "" : ("; moved since build " + std::to_string(kWrittenForBuild) + ": " + moved).c_str());
}

// Finds what the export reads and hooks the session pump; at start-up, or when `map on` turns on
// a map that dtserver.toml had off. Both run on the game thread.
bool Install() {
    const auto& c = Cfg();
    g_text = aob::ModuleSection(nullptr, ".text");
    LocateFields();
    {
        auto pat = aob::ParsePattern(kRockHullSig);
        auto hits = aob::FindAll(g_text, *pat, 2);
        if (hits.size() == 1) {
            auto at = reinterpret_cast<std::uintptr_t>(hits[0]);
            g_rockHulls = at + 14 + std::uintptr_t(std::intptr_t(Rd<std::int32_t>(at + 10))) + 8;
        } else {
            DT_WARN("map: the rock size function matched %zu time(s); rocks get a stand-in shape", hits.size());
        }
    }
    {
        auto pat = aob::ParsePattern(kBodyPoseSig);
        auto hits = aob::FindAll(g_text, *pat, 2);
        if (hits.size() == 1)
            g_bodyPose = reinterpret_cast<BodyPoseFn>(hits[0]);
        else
            DT_WARN("map: the body reader matched %zu time(s); rocks and felled trees show where the site put them", hits.size());
    }
    std::string why;
    bool ok = FindMachines(&why) && InstallPump(&why);
    {
        std::lock_guard lk(g_mu);
        g_state = ok ? "exporting to " + g_dirUtf8 : "off: " + why;
    }
    if (!ok) {
        DT_ERROR("map: off (%s)", why.c_str());
        return false;
    }
    g_installed = true;
    CreateDirectoryW(g_dir.c_str(), nullptr);
    g_writer = std::thread(WriterLoop);
    g_writer.detach();
    DT_INFO("map: hooked the session pump (machines at +0x%llx, players at +0x%llx); writing %s: machines and players "
            "every %d s, ground, trees and rocks every %d s",
            (unsigned long long)g_machines, (unsigned long long)g_players, g_dirUtf8.c_str(), c.mapIntervalS,
            c.mapGroundIntervalS);
    return true;
}

// Off: the hook stays (it can't be taken out safely) but returns at once. On again: everything
// is read and written afresh, as at start-up.
std::string SetEnabled(bool on) {
    Cfg().mapEnabled = on;
    if (!on) {
        g_pass = GroundPass{};
        std::lock_guard lk(g_mu);
        g_state = "off (turned off from the console or the web manager)";
        DT_INFO("map: turned off");
        return "map off: nothing is read or written until it is turned on again";
    }
    g_lastEntities = g_lastGroundStart = g_lastObjects = -1e9;
    g_lastGroundHash = g_lastObjectsHash = 0;
    g_pubWater.clear();
    if (!g_installed) {
        if (!Install()) return "map " + MapState();
    } else {
        std::lock_guard lk(g_mu);
        g_state = "exporting to " + g_dirUtf8;
        DT_INFO("map: turned on");
    }
    return "map on: exporting to " + g_dirUtf8;
}

}  // namespace

void MapInstall() {
    const auto& c = Cfg();
    g_dirUtf8 = ResolvePath(c.dataDir.empty() ? "serverdata" : c.dataDir) + "\\dtmap";
    g_dir = Wide(g_dirUtf8);
    if (!c.mapEnabled) {
        std::lock_guard lk(g_mu);
        g_state = "off in dtserver.toml ([map] enabled = false); `map on` turns it on";
        return;
    }
    Install();
}

std::string MapCommand(const std::string& arg) {
    if (arg == "probe") {
        g_probe = true;
        return "probe queued: the next tick writes it to the log";
    }
    if (arg == "on" || arg == "off") return SetEnabled(arg == "on");
    if (arg == "now") {
        if (!Cfg().mapEnabled || !g_installed) return "map " + MapState();
        g_now = true;
        return "export queued for the next tick";
    }
    char cost[160];
    std::snprintf(cost, sizeof cost, "; last pass on the game thread: entities %.2f ms, objects %.2f ms, ground %.2f ms",
                  g_msEntities.load(), g_msObjects.load(), g_msGround.load());
    std::lock_guard lk(g_mu);
    bool on = Cfg().mapEnabled && g_state.rfind("exporting", 0) == 0;
    return "map " + g_state + (on ? PartsNote() + cost : "");
}

std::string MapState() {
    std::lock_guard lk(g_mu);
    return g_state + (g_state.rfind("exporting", 0) == 0 ? PartsNote() : "");
}

}  // namespace dt::srv
