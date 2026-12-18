// Code patches against dirttown.exe. Each one checks its signature first and switches itself off,
// naming the game build, when the signature is missing. The shim's core (fake Steam and GNS
// networking) needs no patch, so a game update degrades features instead of breaking the server.
#include <windows.h>

#include <cstring>
#include <iterator>
#include <mutex>

#include "../common/aob.h"
#include "../common/crew.h"
#include "../common/log.h"
#include "server.h"

namespace dt::srv {

namespace {

// RE ledger Q7, build 27140130 at 0x140b53d8b, inside the host's hello handler:
//   lea rax,[rsp+0x250]; mov [rsp+0x70],rax; cmp r8d,3; jg <"a joiner is turned away, the
//   session holds %d players">
// The game turns a joiner away when the count already exceeds 3: four seats with the host's.
// Build 27366926 at 0x140bc56be: cmp r10d,3; jle +9; test sil,sil; jne <turned away>; lea rax,[rsp+0x230].
// Build 27184849 matched "4C 8D BC 24 ?? ?? 00 00 41 83 F8 03 0F 8F ?? ?? ?? ??" + 11.
// Build 27140130 matched "48 8D 84 24 ?? ?? 00 00 48 89 44 24 ?? 41 83 F8 03 0F 8F" + 16.
constexpr const char* kCapSig =
    "41 83 FA 03 7E 09 40 84 F6 0F 85 ?? ?? ?? ?? 48 8D 84 24 ?? ?? 00 00";
constexpr int kCapImmOffset = 3;
constexpr int kGameCap = 4;
constexpr int kMaxCap = 8;  // the link mask is 8 bits ("linked 0x%02x"); arrays past 8 are unproven

// RE ledger Q6, build 27140130 at 0x140c8e460, inside the per-tick walker visibility pass
// (0x140c8ddb0, which logs "%s %s at tick %d" with "stowed" or "shown"). Every player slot has a
// walker machine, the figure. For the local player's own walker:
//   mov r14d,1                      ; stowed
//   cmp dword [rdi+0x15070],2       ; on foot (control mode 2)?
//   jne <apply>                     ; no: stays stowed
//   cmp [rdi+0x1506c],esi           ; controlling this walker?
//   setne r14b                      ; shown only then
// Turning the jne into a jmp keeps the server's figure stowed: its collision shapes go off, and
// its state frames tell every player it is stowed, so they hide it as they hide a figure that
// sits in a machine. Remote players' walkers take the other branch and are untouched.
constexpr const char* kHideSig =
    "41 BE 01 00 00 00 83 BF ?? ?? ?? ?? 02 0F 85 ?? ?? ?? ?? 39 B7 ?? ?? ?? ?? 41 0F 95 C6";
constexpr int kHideJccOffset = 13;
constexpr std::uint8_t kHideOn[2] = {0x90, 0xE9};   // nop; jmp rel32 (same target, same next ip)
constexpr std::uint8_t kHideOff[2] = {0x0F, 0x85};  // jne rel32

// RE ledger Q10, build 27140130: the offscreen flag at 0x142712821, which the release build's
// argument parser never sets (`--offscreen` is refused). The renderer's frame-ready check
// (0x1412e3490) reads it first:
//   sub rsp,0x38; cmp byte [rip+flag],0; je <window>; movzx eax,byte [rip+flag-1]; test al,al; je
// With it set the window loop opens a hidden window, never claims it for the GPU (no swapchain,
// nothing presented) and sends audio to the dummy device. It must be set before the window opens.
constexpr const char* kOffscreenSig =
    "48 83 EC 38 80 3D ?? ?? ?? ?? 00 74 ?? 0F B6 05 ?? ?? ?? ?? 84 C0 74 ??";
constexpr int kOffscreenDispOffset = 6;   // rel32 of the cmp
constexpr int kOffscreenNextIp = 11;      // the cmp ends here

// Offscreen, the game paces its frames itself (0x1412e3390): it sleeps until the next frame time,
// then moves that on by an interval in nanoseconds held in .data (0x141ae4ec0, 16666667 = 60 fps).
//   call <SDL_GetTicksNS>; mov rcx,[rbx+0x28]; mov rdx,rax; cmp rax,rcx; jb <sleep>; mov rax,[rip+interval]
constexpr const char* kFrameIntervalSig =
    "E8 ?? ?? ?? ?? 48 8B 4B 28 48 89 C2 48 39 C8 0F 82 ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 4C 8D 04 41";
constexpr int kFrameIntervalDisp = 24;
constexpr int kFrameIntervalNextIp = 28;

// RE ledger Q14, build 27184849 at 0x140eddb0a, where the host pays for a player's sale. The
// crew is the n the seller's game sent with it (an argument on the stack), G is in rbx:
//   mov edx,[rsp+0x190]; lea r8,[rbx+pay]; vmovupd xmm0,xmm7; call <pay>
// The seller's n counts the server's seat. A jmp to a stub counts the host's own player list
// instead, less the server's seat, and writes it back so the "sell:" log line shows it too.
constexpr const char* kPeerSaleSig = "8B 94 24 ?? ?? 00 00 4C 8D 83 ?? ?? ?? ?? C5 F9 10 C7 E8";
constexpr int kPeerSaleLen = 7;  // the mov the jmp replaces

std::mutex g_mu;
std::uint8_t* g_capSite = nullptr;
bool g_offscreen = false;
int g_cap = kGameCap;
std::uint8_t* g_hideSite = nullptr;
bool g_hide = false;
std::uint64_t* g_frameIntervalPtr = nullptr;
int g_currentFps = 60;
volatile std::uint8_t* g_crewFlag = nullptr;  // in the stub's page: 1 = the server is not crew
std::vector<PatchStatus> g_status;

void SetStatus(const std::string& name, bool applied, const std::string& detail) {
    for (auto& s : g_status)
        if (s.name == name) {
            s.applied = applied;
            s.detail = detail;
            return;
        }
    g_status.push_back({name, applied, detail});
}

bool FindCapSite(std::string* detail) {
    auto pat = aob::ParsePattern(kCapSig);
    auto hits = aob::FindAll(aob::ModuleSection(nullptr, ".text"), *pat, 4);
    if (hits.size() != 1) {
        *detail = "signature matched " + std::to_string(hits.size()) + " time(s) in game build " +
                  std::to_string(Cfg().buildId) + "; refresh it (docs/runbook.md)";
        return false;
    }
    g_capSite = hits[0] + kCapImmOffset;
    return true;
}

}  // namespace

bool PatchSetCap(int cap, std::string* detail) {
    std::lock_guard lk(g_mu);
    if (cap < 2 || cap > kMaxCap) {
        *detail = "cap must be 2.." + std::to_string(kMaxCap) + " (seats including the server's own)";
        return false;
    }
    if (!g_capSite && !FindCapSite(detail)) {
        SetStatus("player_cap", false, *detail);
        return false;
    }
    std::uint8_t imm = std::uint8_t(cap - 1);
    if (!aob::WriteCode(g_capSite, &imm, 1)) {
        *detail = "VirtualProtect failed";
        return false;
    }
    g_cap = cap;
    *detail = "cap " + std::to_string(cap) + " (" + std::to_string(cap - 1) + " players besides the server)";
    if (cap > kGameCap) *detail += "; above the game's 4 is experimental";
    SetStatus("player_cap", true, *detail);
    DT_INFO("patch: %s", detail->c_str());
    return true;
}

int CurrentCap() {
    std::lock_guard lk(g_mu);
    return g_cap;
}

bool PatchSetHide(bool on, std::string* detail) {
    std::lock_guard lk(g_mu);
    if (!g_hideSite) {
        auto pat = aob::ParsePattern(kHideSig);
        auto hits = aob::FindAll(aob::ModuleSection(nullptr, ".text"), *pat, 4);
        if (hits.size() != 1) {
            *detail = "signature matched " + std::to_string(hits.size()) + " time(s) in game build " +
                      std::to_string(Cfg().buildId) + "; refresh it (docs/runbook.md)";
            SetStatus("hide_server", false, *detail);
            return false;
        }
        if (hits[0][kHideJccOffset] != kHideOff[0] || hits[0][kHideJccOffset + 1] != kHideOff[1]) {
            *detail = "the branch at the signature is not a jne";
            SetStatus("hide_server", false, *detail);
            return false;
        }
        g_hideSite = hits[0] + kHideJccOffset;
    }
    if (!aob::WriteCode(g_hideSite, on ? kHideOn : kHideOff, 2)) {
        *detail = "VirtualProtect failed";
        return false;
    }
    g_hide = on;
    if (g_crewFlag) *g_crewFlag = on ? 1 : 0;
    *detail = on ? "the server's figure stays stowed; players do not see it" : "the server's figure is shown";
    SetStatus("hide_server", on, *detail);
    DT_INFO("patch: hide_server %s", on ? "on" : "off");
    return true;
}

bool HideApplied() {
    std::lock_guard lk(g_mu);
    return g_hide;
}

bool OffscreenApplied() {
    std::lock_guard lk(g_mu);
    return g_offscreen;
}

bool PatchSetFps(int fps) {
    std::lock_guard lk(g_mu);
    if (!g_frameIntervalPtr || fps <= 0 || fps > 240) return false;
    if (g_currentFps == fps) return true;
    DWORD old;
    if (!VirtualProtect(g_frameIntervalPtr, 8, PAGE_READWRITE, &old)) return false;
    *g_frameIntervalPtr = 1'000'000'000ull / std::uint64_t(fps);
    VirtualProtect(g_frameIntervalPtr, 8, old, &old);
    g_currentFps = fps;
    return true;
}

int CurrentFps() {
    std::lock_guard lk(g_mu);
    return g_currentFps;
}

namespace {
void ApplyOffscreen() {
    std::lock_guard lk(g_mu);
    if (!Cfg().offscreen) {
        SetStatus("offscreen", false, "off in dtserver.toml ([render] offscreen = false): the game draws to its window");
        return;
    }
    auto pat = aob::ParsePattern(kOffscreenSig);
    auto hits = aob::FindAll(aob::ModuleSection(nullptr, ".text"), *pat, 4);
    if (hits.size() != 1) {
        std::string d = "signature matched " + std::to_string(hits.size()) + " time(s) in game build " +
                        std::to_string(Cfg().buildId) + "; the game draws to its window";
        SetStatus("offscreen", false, d);
        DT_ERROR("patch offscreen off: %s", d.c_str());
        return;
    }
    std::int32_t disp;
    std::memcpy(&disp, hits[0] + kOffscreenDispOffset, 4);
    auto* flag = reinterpret_cast<volatile std::uint8_t*>(hits[0] + kOffscreenNextIp + disp);
    *flag = 1;  // .bss, already writable
    g_offscreen = true;
    std::string detail = "hidden window, nothing presented, audio to the dummy device";

    int fps = Cfg().maxFps;
    if (fps > 0 || Cfg().idleFps > 0) {
        auto ipat = aob::ParsePattern(kFrameIntervalSig);
        auto ihits = aob::FindAll(aob::ModuleSection(nullptr, ".text"), *ipat, 4);
        if (ihits.size() == 1) {
            std::memcpy(&disp, ihits[0] + kFrameIntervalDisp, 4);
            g_frameIntervalPtr = reinterpret_cast<std::uint64_t*>(ihits[0] + kFrameIntervalNextIp + disp);
            int targetFps = fps > 0 ? fps : 60;
            DWORD old;
            if (VirtualProtect(g_frameIntervalPtr, 8, PAGE_READWRITE, &old)) {
                *g_frameIntervalPtr = 1'000'000'000ull / std::uint64_t(targetFps);
                VirtualProtect(g_frameIntervalPtr, 8, old, &old);
                g_currentFps = targetFps;
                detail += "; " + std::to_string(targetFps) + " frames a second";
                if (Cfg().idleFps > 0) detail += " (idle " + std::to_string(Cfg().idleFps) + " fps)";
                if (targetFps < 30) detail += " (below 30 the simulation runs slower than real time)";
            }
        } else {
            detail += "; frame pacing signature missing, the game's 60 frames a second";
        }
    }
    SetStatus("offscreen", true, detail);
    DT_INFO("patch: offscreen on (flag at %p): %s", (const void*)flag, detail.c_str());
}
}  // namespace

namespace {
// RE ledger Q10. The game draws through SDL3's GPU API, linked into the exe. Every draw and blit
// ends in one of these SDL functions, each of which names itself in its parameter checks. Making
// them return at once leaves render passes, uploads, compute, fences and read-backs working, but
// no triangle is ever shaded: on llvmpipe one drawn frame cost ~5 s of CPU, which a server can't
// spend. Compute dispatches must stay: the grains (falling soil) are simulated by compute shaders
// and read back every tick, and the ground kernel they collide with is compute too.
constexpr const char* kDrawFns[] = {
    "SDL_DrawGPUPrimitives_REAL",         "SDL_DrawGPUIndexedPrimitives_REAL",
    "SDL_DrawGPUPrimitivesIndirect_REAL", "SDL_DrawGPUIndexedPrimitivesIndirect_REAL",
    "SDL_BlitGPUTexture_REAL",
};

void ApplyNoDraw() {
    std::lock_guard lk(g_mu);
    if (Cfg().draw) {
        SetStatus("no_draw", false, "off ([render] draw = true): the game renders every frame");
        return;
    }
    void* fns[std::size(kDrawFns)] = {};
    for (std::size_t i = 0; i < std::size(kDrawFns); ++i) {
        fns[i] = aob::FunctionNamingString(kDrawFns[i]);
        if (!fns[i]) {
            std::string d = std::string("no unique function names ") + kDrawFns[i] + " in game build " +
                            std::to_string(Cfg().buildId) + "; the game renders every frame";
            SetStatus("no_draw", false, d);
            DT_ERROR("patch no_draw off: %s", d.c_str());
            return;
        }
    }
    const std::uint8_t ret = 0xC3;
    for (void* f : fns)
        if (!aob::WriteCode(f, &ret, 1)) {
            SetStatus("no_draw", false, "VirtualProtect failed");
            return;
        }
    SetStatus("no_draw", true, "draws and blits do nothing; compute (grains, ground) still runs");
    DT_INFO("patch: no_draw on (%zu SDL functions return at once)", std::size(kDrawFns));
}
}  // namespace

namespace {
void Put32(std::uint8_t* p, std::int32_t v) { std::memcpy(p, &v, 4); }
std::int32_t Rel32(const std::uint8_t* from, const void* to) {
    return std::int32_t(reinterpret_cast<std::intptr_t>(to) - reinterpret_cast<std::intptr_t>(from));
}

void ApplyCrew() {
    std::lock_guard lk(g_mu);
    auto fail = [](const std::string& why) {
        std::string d = why + " in game build " + std::to_string(Cfg().buildId) + "; the server's seat is paid";
        SetStatus("crew", false, d);
        DT_ERROR("patch crew off: %s", d.c_str());
    };
    std::string why;
    auto sell = dt::crew::FindSellSite(&why);
    if (!sell) return fail(why);
    auto pat = aob::ParsePattern(kPeerSaleSig);
    auto hits = aob::FindAll(aob::ModuleSection(nullptr, ".text"), *pat, 4);
    if (hits.size() != 1)
        return fail("the peer sale signature matched " + std::to_string(hits.size()) + " time(s)");
    std::uint8_t* site = hits[0];
    std::int32_t stackCrew;
    std::memcpy(&stackCrew, site + 3, 4);

    std::uint8_t* mem = aob::AllocNear(site);
    if (!mem) return fail("no free page near the game's code");
    std::uint8_t* flag = mem + 0x80;
    std::uint8_t* p = mem;
    auto emit = [&](std::initializer_list<std::uint8_t> b) {
        for (auto x : b) *p++ = x;
    };
    std::memcpy(p, site, kPeerSaleLen);  // mov edx,[rsp+n]: the seller's count
    p += kPeerSaleLen;
    emit({0x80, 0x3D, 0, 0, 0, 0, 0x00});  // cmp byte [rip+flag],0
    Put32(p - 5, Rel32(p, flag));
    emit({0x74, 0x2C});  // je back
    emit({0x48, 0x8B, 0x83});  // mov rax,[rbx+end]
    Put32(p, sell->listEnd), p += 4;
    emit({0x48, 0x2B, 0x83});  // sub rax,[rbx+begin]
    Put32(p, sell->listBegin), p += 4;
    emit({0x48, 0xC1, 0xF8, 0x03});              // sar rax,3
    emit({0x69, 0xC0, 0xCD, 0xCC, 0xCC, 0xCC});  // imul eax,eax,0xcccccccd: entries of 40 bytes
    emit({0x8D, 0x50, 0xFF});                    // lea edx,[rax-1]: less the server's seat
    emit({0x83, 0xFA, 0x01, 0x7D, 0x05});        // cmp edx,1; jge store
    emit({0xBA, 0x01, 0x00, 0x00, 0x00});        // mov edx,1
    emit({0x89, 0x94, 0x24});                    // store: mov [rsp+n],edx
    Put32(p, stackCrew), p += 4;
    emit({0xE9, 0, 0, 0, 0});  // back: jmp to after the mov
    Put32(p - 4, Rel32(p, site + kPeerSaleLen));
    *flag = g_hide ? 1 : 0;
    FlushInstructionCache(GetCurrentProcess(), mem, std::size_t(p - mem));

    std::uint8_t jmp[kPeerSaleLen] = {0xE9, 0, 0, 0, 0, 0x90, 0x90};
    Put32(jmp + 1, Rel32(site + 5, mem));
    if (!aob::WriteCode(site, jmp, sizeof jmp)) return fail("VirtualProtect failed");
    g_crewFlag = flag;
    SetStatus("crew", true, "while hide_server is on, a sale's crew leaves out the server's seat");
    DT_INFO("patch: crew on (stub at %p, player list at G+0x%x)", (void*)mem, unsigned(sell->listBegin));
}
}  // namespace

void PatchesApply() {
    ApplyOffscreen();
    ApplyNoDraw();
    TuneGameSettings();
    DirectHostInstall();
    MapInstall();
    std::string detail;
    int want = Cfg().playerCap;
    if (want != kGameCap) {
        if (!PatchSetCap(want, &detail)) DT_ERROR("patch player_cap off: %s", detail.c_str());
    } else {
        std::lock_guard lk(g_mu);
        SetStatus("player_cap", false, "game default 4; the hidden server takes one seat");
    }
    ApplyCrew();
    if (Cfg().hideServer) {
        if (!PatchSetHide(true, &detail)) DT_ERROR("patch hide_server off: %s", detail.c_str());
    } else {
        std::lock_guard lk(g_mu);
        SetStatus("hide_server", false, "off in dtserver.toml (hide_server = false)");
    }
    std::lock_guard lk(g_mu);
    SetStatus("autosave", false, "waits on RE ledger Q5 (the save routine)");
}

std::vector<PatchStatus> PatchesStatus() {
    std::string map = MapState();  // its own lock
    std::lock_guard lk(g_mu);
    auto out = g_status;
    out.push_back({"map", map.rfind("exporting", 0) == 0, map});
    return out;
}

}  // namespace dt::srv
