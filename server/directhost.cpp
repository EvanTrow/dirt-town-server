// Hosts a chosen site straight from the game's start-up, with no menus to click.
//
// RE ledger Q4, build 27140130. main (0x141ad0d00) ends by calling the window loop (0x1407a5060):
//   rcx    site      std::string, a site .toml to open at start; empty = the main menu
//   rdx    session   options; its first word non-zero = host the session (0 = play alone)
//   [rsp+0x20] fresh  byte: start the site over instead of loading its latest save
//   [rsp+0x28] save   std::string, a .save file to load; empty = the site's latest save
// The release build parses none of these from its command line (only --version and +connect),
// but the window loop still honours them: with a site and the host word set, it opens the site,
// loads its save and opens a hosted session, exactly as the menu's HOST does.
//
// The shim redirects that one call (call rel32) to a small stub that fills the fields in from
// [host] in dtserver.toml, then jumps on to the window loop with every register and stack
// argument as main left them. Nothing else in the game is changed.
#include <windows.h>

#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../common/aob.h"
#include "../common/log.h"
#include "server.h"

namespace dt::srv {

namespace {

// Build 27366926 (main 0x141c130f0 calls the window loop 0x14091f850; same rcx/rdx/[rsp+0x20]/[rsp+0x28] args):
//   lea rax,[rsp+0x1b0]; mov [rsp+0x28],rax; movzx eax,byte [rsp+0x2db]; mov [rsp+0x38],rdi;
//   mov [rsp+0x20],eax; call <window loop>; mov rcx,rdi; mov r14d,eax
// Build 27184849 matched "4C 89 84 24 ?? ?? 00 00 45 31 C0 C6 84 24 ?? ?? 00 00 00 C6 84 24 ?? ?? 00 00 00 E8 ?? ?? ?? ?? 48 89 E9 89 84 24" + 27.
// Build 27140130 matched "48 89 7C 24 78 C6 84 24 ?? ?? 00 00 00 4C 89 9C 24 ?? ?? 00 00 E8" + 21.
constexpr const char* kCallSig =
    "48 8D 84 24 ?? ?? 00 00 48 89 44 24 28 0F B6 84 24 ?? ?? 00 00 48 89 7C 24 38 89 44 24 20 "
    "E8 ?? ?? ?? ?? 48 89 F9 41 89 C6";
constexpr int kCallOffset = 30;

// libstdc++ (MinGW) std::string: pointer, length, then a 16-byte buffer for short strings or the
// capacity. The game frees a long string with the CRT's free, so it must come from its malloc.
struct GameString {
    char* ptr;
    std::size_t len;
    union {
        std::size_t cap;
        char buf[16];
    };
};
static_assert(sizeof(GameString) == 32);

using MallocFn = void* (*)(std::size_t);
MallocFn g_malloc = nullptr;

std::string g_state = "off";
bool g_installed = false;
std::string g_site;      // resolved site path
std::string g_savePath;  // resolved save path, or empty

bool AssignGameString(GameString* s, const std::string& value) {
    if (!s) return false;
    if (value.size() < sizeof(s->buf)) {
        // A short string lives in its own buffer, whatever it held before; a long one it held
        // leaks, which is a few bytes once at start-up.
        s->ptr = s->buf;
        std::memcpy(s->buf, value.c_str(), value.size() + 1);
        s->len = value.size();
        return true;
    }
    if (!g_malloc) return false;
    char* p = static_cast<char*>(g_malloc(value.size() + 1));
    if (!p) return false;
    std::memcpy(p, value.c_str(), value.size() + 1);
    s->ptr = p;
    s->len = value.size();
    s->cap = value.size();
    return true;
}

bool IsPath(const std::string& s) {
    return s.find_first_of("/\\") != std::string::npos ||
           (s.size() > 5 && s.compare(s.size() - 5, 5, ".toml") == 0);
}

std::string SiteDisplayName(const std::string& resolvedPath, const std::string& raw) {
    // Try reading `name = "..."` from the site's .toml so custom paths show cleanly in-game.
    std::ifstream in(resolvedPath);
    if (in) {
        std::string line;
        for (int i = 0; i < 15 && std::getline(in, line); ++i) {
            auto pos = line.find("name");
            if (pos == std::string::npos) continue;
            bool onlySpace = true;
            for (std::size_t j = 0; j < pos; ++j)
                if (line[j] != ' ' && line[j] != '\t') { onlySpace = false; break; }
            if (!onlySpace) continue;
            auto eq = line.find('=', pos + 4);
            if (eq == std::string::npos) continue;
            auto q1 = line.find('"', eq + 1);
            if (q1 == std::string::npos) continue;
            auto q2 = line.find('"', q1 + 1);
            if (q2 != std::string::npos && q2 > q1 + 1) return line.substr(q1 + 1, q2 - q1 - 1);
        }
    }
    auto sep = raw.find_last_of("/\\");
    std::string base = sep == std::string::npos ? raw : raw.substr(sep + 1);
    if (base.size() > 5 && base.compare(base.size() - 5, 5, ".toml") == 0) base.resize(base.size() - 5);
    return base.empty() ? raw : base;
}

// Called by the stub on the game's main thread, just before the window loop starts.
void Prepare(GameString* site, std::uint16_t* session, std::uint64_t* stackArgs) {
    auto* fresh = reinterpret_cast<std::uint8_t*>(&stackArgs[0]);
    auto* save = reinterpret_cast<GameString*>(stackArgs[1]);
    if (!AssignGameString(site, g_site)) {
        g_state = "could not hand the site path to the game";
        DT_ERROR("host: %s", g_state.c_str());
        return;
    }
    if (!g_savePath.empty() && !AssignGameString(save, g_savePath))
        DT_WARN("host: could not hand the save path to the game; it loads the latest save");
    *fresh = Cfg().hostSave == "new" ? 1 : 0;
    *session = 1;
    std::string displaySite = SiteDisplayName(g_site, Cfg().hostSite);
    QuerySetSite(displaySite);
    g_state = "hosting " + displaySite + " from start-up (" +
              (Cfg().hostSave.empty() ? std::string("latest save") : Cfg().hostSave) + ")";
    DT_INFO("host: the game opens %s and hosts it; save: %s", g_site.c_str(),
            *fresh ? "a fresh start" : (g_savePath.empty() ? "the latest" : g_savePath.c_str()));
}

// push rcx/rdx/r8/r9; sub rsp,0x28; lea r8,[rsp+0x70]; mov rax,Prepare; call rax; add rsp,0x28;
// pop r9/r8/rdx/rcx; mov rax,<window loop>; jmp rax
std::uint8_t* BuildStub(void* nearTo, void* target) {
    std::uint8_t* mem = nullptr;
    auto base = reinterpret_cast<std::uintptr_t>(nearTo) & ~std::uintptr_t(0xFFFF);
    for (std::uintptr_t step = 1; step < 0x6000 && !mem; ++step) {  // up to ~1.5 GB either side
        for (int dir : {-1, 1}) {
            std::uintptr_t a = base + std::uintptr_t(dir) * step * 0x10000;
            mem = static_cast<std::uint8_t*>(
                VirtualAlloc(reinterpret_cast<void*>(a), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
            if (mem) break;
        }
    }
    if (!mem) return nullptr;
    std::uint8_t code[] = {
        0x51, 0x52, 0x41, 0x50, 0x41, 0x51,        // push rcx; push rdx; push r8; push r9
        0x48, 0x83, 0xEC, 0x28,                    // sub rsp, 0x28
        0x4C, 0x8D, 0x44, 0x24, 0x70,              // lea r8, [rsp+0x70]  (main's 5th argument)
        0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,        // mov rax, Prepare
        0xFF, 0xD0,                                // call rax
        0x48, 0x83, 0xC4, 0x28,                    // add rsp, 0x28
        0x41, 0x59, 0x41, 0x58, 0x5A, 0x59,        // pop r9; pop r8; pop rdx; pop rcx
        0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,        // mov rax, window loop
        0xFF, 0xE0,                                // jmp rax
    };
    auto prep = reinterpret_cast<std::uint64_t>(&Prepare);
    auto dest = reinterpret_cast<std::uint64_t>(target);
    std::memcpy(code + 17, &prep, 8);
    std::memcpy(code + 39, &dest, 8);
    std::memcpy(mem, code, sizeof code);
    FlushInstructionCache(GetCurrentProcess(), mem, sizeof code);
    return mem;
}

std::string ResolveSite(const std::string& site) {
    if (IsPath(site)) return site;
    return Cfg().baseDir + "data/sites/" + site + "/" + site + ".toml";  // as main resolves a stem
}

std::string ResolveSave(const std::string& save) {
    if (save.empty() || save == "new" || save == "latest") return {};
    if (save.find_first_of("/\\") != std::string::npos) return save;
    std::string name = save;
    if (name.size() < 5 || name.compare(name.size() - 5, 5, ".save") != 0) name += ".save";
    return GameDataHome() + "saves\\" + name;
}

}  // namespace

std::string GameDataHome() {
    // The game's per-account folder under its data folder: <APPDATA>\Dirt Town\<account id>\,
    // where the account id is the low 32 bits of the SteamID the fake Steam reports.
    std::string root = Cfg().dataDir.empty() ? std::string() : ResolvePath(Cfg().dataDir);
    if (root.empty()) {
        char buf[MAX_PATH];
        DWORD n = GetEnvironmentVariableA("APPDATA", buf, MAX_PATH);
        root.assign(buf, n);
    }
    if (!root.empty() && root.back() != '\\' && root.back() != '/') root += '\\';
    return root + "Dirt Town\\" + std::to_string(std::uint32_t(ServerSteamId())) + "\\";
}

void TuneGameSettings() {
    // Nobody looks at an offscreen server, so its render targets can be as small and plain as
    // the game allows. The game reads settings.machine.toml after Steam starts (its folder is
    // named after the account), which is after this runs. Other keys (tick_hz...) are kept.
    if (!Cfg().lowSettings || !OffscreenApplied()) return;
    static const std::pair<const char*, const char*> kKeys[] = {
        {"width", "640"},        {"height", "400"},      {"fullscreen", "false"},
        {"graphics", "\"low\""}, {"render_scale", "50"}, {"mirrors", "false"},
    };
    std::string dir = GameDataHome();
    std::string path = dir + "settings.machine.toml";
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        for (std::string l; std::getline(in, l);) {
            if (!l.empty() && l.back() == '\r') l.pop_back();
            lines.push_back(l);
        }
    }
    int changed = 0;
    for (auto& [key, value] : kKeys) {
        std::string want = std::string(key) + " = " + value;
        bool found = false;
        for (auto& l : lines) {
            std::size_t eq = l.find('=');
            if (eq == std::string::npos) continue;
            std::string k = l.substr(0, eq);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            if (k != key) continue;
            found = true;
            if (l != want) {
                l = want;
                ++changed;
            }
        }
        if (!found) {
            lines.push_back(want);
            ++changed;
        }
    }
    if (!changed) return;
    // The folder exists once the game has run; create it for a first start.
    for (std::size_t i = dir.find('\\', 3); i != std::string::npos; i = dir.find('\\', i + 1))
        CreateDirectoryA(dir.substr(0, i).c_str(), nullptr);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    for (auto& l : lines) out << l << "\n";
    if (out) DT_INFO("render: low settings written to %s (%d change(s))", path.c_str(), changed);
    else DT_WARN("render: could not write %s", path.c_str());
}

void DirectHostInstall() {
    const auto& c = Cfg();
    if (c.hostSite.empty()) {
        g_state = "off ([host] site is empty); the menus or [autohost] decide";
        return;
    }
    auto pat = aob::ParsePattern(kCallSig);
    auto hits = aob::FindAll(aob::ModuleSection(nullptr, ".text"), *pat, 4);
    if (hits.size() != 1) {
        g_state = "signature matched " + std::to_string(hits.size()) + " time(s) in game build " +
                  std::to_string(c.buildId) + "; the game starts at its menu";
        DT_ERROR("host: %s", g_state.c_str());
        return;
    }
    std::uint8_t* call = hits[0] + kCallOffset;
    std::int32_t rel;
    std::memcpy(&rel, call + 1, 4);
    void* windowLoop = call + 5 + rel;

    if (HMODULE crt = GetModuleHandleA("ucrtbase.dll"))
        g_malloc = reinterpret_cast<MallocFn>(GetProcAddress(crt, "malloc"));
    g_site = ResolveSite(c.hostSite);
    g_savePath = ResolveSave(c.hostSave);

    std::uint8_t* stub = BuildStub(call, windowLoop);
    if (!stub) {
        g_state = "no memory for the hook near the game";
        DT_ERROR("host: %s", g_state.c_str());
        return;
    }
    std::int64_t newRel = reinterpret_cast<std::int64_t>(stub) - reinterpret_cast<std::int64_t>(call + 5);
    if (newRel < INT32_MIN || newRel > INT32_MAX) {
        g_state = "the hook landed too far from the game";
        DT_ERROR("host: %s", g_state.c_str());
        return;
    }
    std::int32_t r32 = std::int32_t(newRel);
    if (!aob::WriteCode(call + 1, &r32, 4)) {
        g_state = "VirtualProtect failed";
        DT_ERROR("host: %s", g_state.c_str());
        return;
    }
    g_installed = true;
    g_state = "waiting for the game's start-up to open " + SiteDisplayName(g_site, c.hostSite);
    DT_INFO("host: hooked main's call into the window loop at %p; site %s", (void*)call, g_site.c_str());
}

bool DirectHostEnabled() { return g_installed; }

std::string DirectHostState() { return g_state; }

}  // namespace dt::srv
