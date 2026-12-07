// Code patches against dirttown.exe. Each one checks its signature first and switches itself off,
// naming the game build, when the signature is missing. The shim's core (fake Steam and GNS
// networking) needs no patch, so a game update degrades features instead of breaking the server.
#include <windows.h>

#include <cstring>
#include <iterator>
#include <mutex>

#include "../common/aob.h"
#include "../common/log.h"
#include "server.h"

namespace dt::srv {

namespace {

// RE ledger Q7, build 27140130 at 0x140b53d8b, inside the host's hello handler:
//   lea rax,[rsp+0x250]; mov [rsp+0x70],rax; cmp r8d,3; jg <"a joiner is turned away, the
//   session holds %d players">
// The game turns a joiner away when the count already exceeds 3: four seats with the host's.
// Build 27184849 at 0x140b9487a: lea r15,[rsp+0x250]; cmp r8d,3; jg <the same message>.
// Build 27140130 matched "48 8D 84 24 ?? ?? 00 00 48 89 44 24 ?? 41 83 F8 03 0F 8F" + 16.
constexpr const char* kCapSig = "4C 8D BC 24 ?? ?? 00 00 41 83 F8 03 0F 8F ?? ?? ?? ??";
constexpr int kCapImmOffset = 11;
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

std::mutex g_mu;
std::uint8_t* g_capSite = nullptr;
bool g_offscreen = false;
int g_cap = kGameCap;
std::uint8_t* g_hideSite = nullptr;
bool g_hide = false;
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
    if (fps > 0) {
        auto ipat = aob::ParsePattern(kFrameIntervalSig);
        auto ihits = aob::FindAll(aob::ModuleSection(nullptr, ".text"), *ipat, 4);
        if (ihits.size() == 1) {
            std::memcpy(&disp, ihits[0] + kFrameIntervalDisp, 4);
            auto* interval = reinterpret_cast<std::uint64_t*>(ihits[0] + kFrameIntervalNextIp + disp);
            DWORD old;
            if (VirtualProtect(interval, 8, PAGE_READWRITE, &old)) {
                *interval = 1'000'000'000ull / std::uint64_t(fps);
                VirtualProtect(interval, 8, old, &old);
                detail += "; " + std::to_string(fps) + " frames a second";
                if (fps < 30) detail += " (below 30 the simulation runs slower than real time)";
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
