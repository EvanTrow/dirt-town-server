// In-game vehicle switcher (Tab / Shift+Tab) for dtclient.
//
// Hooks the play-frame session pump (same call site as server/worldmap.cpp) to run on the
// game's main thread. When the player presses Tab (or Shift+Tab) while the game window is
// focused (without Alt/Ctrl), it cycles through all drivable, unlocked, unoccupied vehicles
// that belong to the local player (or are unowned) and calls the game's own EnterMachine()
// function, which works in both singleplayer and multiplayer (sending the host seat-ask
// automatically when needed).
#include "switcher.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "../common/aob.h"
#include "../common/log.h"
#include "toast.h"

namespace dt::client {

namespace {

using TicksFn = std::uint64_t (*)();
using EnterFn = void (*)(std::uintptr_t game, std::size_t idx);
using GetMachineFn = void* (*)(std::uintptr_t machinesVec, std::size_t idx);
using FindDrivableFn = void* (*)(void* drivableList, void* machineObj);

constexpr const char* kPumpSig =
    "C5 78 11 9C 24 ?? ?? 00 00 48 89 ?? ?? 89 ?? 80 B9 ?? ?? 00 00 00 74";
constexpr const char* kPumpCallSig =
    "E9 ?? ?? ?? ?? 48 8B 8C 24 ?? ?? ?? 00 4C 89 ?? E8 ?? ?? ?? ?? E9";
constexpr int kPumpCallOffset = 16;

// Build 27535554+: machines is { ptr, count } instead of { begin, end }.
constexpr const char* kEnterSigV2 =
    "41 56 57 56 53 48 83 EC 38 "
    "48 8B 81 ?? ?? ?? ?? "
    "4C 8B 81 ?? ?? ?? ?? "
    "44 8B 0C 90 "
    "48 89 CB 48 89 D6 "
    "44 3B 89 ?? ?? ?? ??";

// Build 27489676 and earlier: machines is { begin, end }.
constexpr const char* kEnterSigV1 =
    "41 57 41 56 57 56 53 48 83 EC 30 "
    "48 8B 81 ?? ?? ?? ?? "
    "4C 8B 81 ?? ?? ?? ?? "
    "44 8B 0C 90 "
    "48 8B 81 ?? ?? ?? ?? "
    "49 29 C0 48 89 CB 48 89 D6 49 C1 F8 03 "
    "44 3B 89 ?? ?? ?? ??";

constexpr std::uintptr_t kMachineNameOff = 0x08;
constexpr std::uintptr_t kMachineStowedOff = 0xA1;
constexpr std::uintptr_t kMetaLockedLenOff = 0x1B0;

SwitcherConfig g_cfg;
TicksFn g_origTicks = nullptr;
EnterFn g_enterMachine = nullptr;
GetMachineFn g_getMachine = nullptr;
FindDrivableFn g_findDrivable1 = nullptr;
FindDrivableFn g_findDrivable2 = nullptr;

std::uintptr_t g_offOwner = 0;
std::uintptr_t g_offMachBeg = 0;
std::uintptr_t g_offMachEnd = 0;
std::uintptr_t g_offLocal = 0;
std::uintptr_t g_offSeated = 0;
std::uintptr_t g_offMeta = 0;
std::uintptr_t g_offDrivList1 = 0;
std::uintptr_t g_offDrivList2 = 0;
std::uintptr_t g_offCurMach = 0;
std::uintptr_t g_offMode = 0;

bool g_keyWasDown = false;
bool g_prevWasDown = false;
ULONGLONG g_lastSwitchMs = 0;

template <class T>
T Rd(std::uintptr_t addr) {
    T v{};
    std::memcpy(&v, reinterpret_cast<const void*>(addr), sizeof(T));
    return v;
}

std::string ReadGameString(std::uintptr_t addr) {
    if (!addr) return {};
    // Dirt Town uses libstdc++ std::string: data pointer at +0, size at +8.
    std::uintptr_t p = Rd<std::uintptr_t>(addr);
    std::uint64_t sz = Rd<std::uint64_t>(addr + 8);
    if (!p || sz == 0 || sz > 96) return {};
    std::string out(static_cast<std::size_t>(sz), '\0');
    std::memcpy(out.data(), reinterpret_cast<const void*>(p), out.size());
    for (char c : out)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) return {};
    return out;
}

bool EndsWith(const std::string& s, const char* suffix) {
    std::size_t n = std::strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// Strip instance suffix like "_2", "_3" to match base machine kind.
std::string BaseMachineKind(const std::string& raw) {
    auto u = raw.rfind('_');
    if (u != std::string::npos && u + 1 < raw.size()) {
        bool allDigits = true;
        for (std::size_t k = u + 1; k < raw.size(); ++k)
            if (raw[k] < '0' || raw[k] > '9') { allDigits = false; break; }
        if (allDigits) return raw.substr(0, u);
    }
    return raw;
}

bool IsNonDrivableKind(const std::string& raw) {
    if (raw.empty()) return true;
    std::string s = BaseMachineKind(raw);
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    if (s.rfind("walker", 0) == 0 || s == "avatar") return true;
    static const char* const kExact[] = {
        "forward_station", "tipper", "flatrack", "bale_trailer", "tipping_trailer", "trailer",
        "screener", "wheeled_crusher", "feeder", "breaker", "bucket", "large_bucket",
        "planing_bucket", "tiltrotator", "rock_claw", "packsled", "hooklift_tipper",
    };
    for (const char* e : kExact)
        if (s == e) return true;
    static const char* const kSuffix[] = {
        "_bucket", "_grapple", "_rake", "_forks", "_fork", "_plow", "_ripper", "_ripper_triple",
        "_wing", "_blade", "_att", "_trailer", "_crusher", "_screener", "_breaker", "_claw",
        "_rotator", "_tipper", "_station", "_sled",
    };
    for (const char* suf : kSuffix)
        if (EndsWith(s, suf)) return true;
    return false;
}

std::string PrettyMachineName(const std::string& raw) {
    if (raw.empty()) return "Vehicle";
    std::string s = raw;
    for (char& c : s)
        if (c == '_') c = ' ';
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = char(s[0] - 'a' + 'A');
    return s;
}

bool IsGameWindowFocused() {
    HWND fg = GetForegroundWindow();
    if (!fg || IsIconic(fg)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid != GetCurrentProcessId()) return false;
    // Ignore when our own F7 server browser window has focus (e.g. typing in its input box).
    wchar_t cls[64] = {};
    if (GetClassNameW(fg, cls, 64) > 0 && std::wcscmp(cls, L"DtBrowser") == 0) return false;
    return true;
}

void ShowSwitchToast(const std::string& msg) {
    if (!g_cfg.toasts) return;
    ToastStart();
    Toast(msg, 2.5);
}

bool g_machIsCount = false;

void DoSwitch(std::uintptr_t g, int dir) {
    if (!g || !g_enterMachine) return;
    std::uintptr_t machBeg = Rd<std::uintptr_t>(g + g_offMachBeg);
    std::uintptr_t machEndOrCnt = Rd<std::uintptr_t>(g + g_offMachEnd);
    if (!machBeg) return;
    std::size_t count = g_machIsCount
        ? static_cast<std::size_t>(machEndOrCnt)
        : (machEndOrCnt > machBeg ? (machEndOrCnt - machBeg) / sizeof(void*) : 0);
    if (count == 0 || count > 2048) return;

    std::uintptr_t ownerArr = Rd<std::uintptr_t>(g + g_offOwner);
    std::uintptr_t seatedArr = Rd<std::uintptr_t>(g + g_offSeated);
    std::uintptr_t metaArr = Rd<std::uintptr_t>(g + g_offMeta);
    if (!ownerArr || !seatedArr || !metaArr) return;

    std::int32_t localSlot = Rd<std::int32_t>(g + g_offLocal);
    std::int32_t mode = Rd<std::int32_t>(g + g_offMode);
    std::int32_t curIdx = (mode == 2) ? Rd<std::int32_t>(g + g_offCurMach) : -1;

    std::vector<std::size_t> owned;
    std::vector<std::size_t> freeVeh;
    owned.reserve(16);
    freeVeh.reserve(16);
    std::size_t skippedOther = 0;

    for (std::size_t i = 0; i < count; ++i) {
        std::uintptr_t m = Rd<std::uintptr_t>(machBeg + i * sizeof(void*));
        if (!m) continue;
        // Skip stowed (hidden/in-storage) machines.
        if (Rd<std::uint8_t>(m + kMachineStowedOff) != 0) continue;
        std::string rawName = ReadGameString(m + kMachineNameOff);
        // Skip walkers, attachments, trailers, forward stations.
        if (IsNonDrivableKind(rawName)) continue;
        // Skip locked machines (e.g. loadout feeder / hooklift trucks).
        std::uintptr_t meta = Rd<std::uintptr_t>(metaArr + i * sizeof(void*));
        if (meta && Rd<std::size_t>(meta + kMetaLockedLenOff) != 0) continue;
        // Skip machines with someone else seated inside.
        std::uint8_t seated = Rd<std::uint8_t>(seatedArr + i);
        if (seated != 0 && static_cast<std::int32_t>(i) != curIdx) continue;
        // Ownership filter:
        // - Own vehicles (owner == localSlot) come first.
        // - Unowned vehicles (owner < 0) and unseated host/server vehicles (owner == 0 in MP)
        //   are appended as free vehicles so players can switch to them too.
        // - Vehicles owned by another human player (owner > 0 && owner != localSlot) are skipped.
        std::int32_t owner = Rd<std::int32_t>(ownerArr + i * sizeof(std::int32_t));
        if (owner > 0 && owner != localSlot) {
            ++skippedOther;
            continue;
        }

        if (owner == localSlot)
            owned.push_back(i);
        else
            freeVeh.push_back(i);
    }

    // Combine own vehicles first, followed by free/unseated host vehicles.
    std::vector<std::size_t> list;
    list.reserve(owned.size() + freeVeh.size());
    list.insert(list.end(), owned.begin(), owned.end());
    list.insert(list.end(), freeVeh.begin(), freeVeh.end());

    if (list.empty()) {
        DT_INFO("switcher: no vehicles (local=%d cur=%d total=%zu skippedOther=%zu)",
                localSlot, curIdx, count, skippedOther);
        ShowSwitchToast("No drivable vehicles available");
        return;
    }

    int curPos = -1;
    for (std::size_t k = 0; k < list.size(); ++k) {
        if (static_cast<std::int32_t>(list[k]) == curIdx) {
            curPos = static_cast<int>(k);
            break;
        }
    }

    std::size_t targetPos = 0;
    if (curPos >= 0) {
        if (list.size() == 1) {
            DT_INFO("switcher: only 1 vehicle (local=%d cur=%d owned=%zu free=%zu skippedOther=%zu)",
                    localSlot, curIdx, owned.size(), freeVeh.size(), skippedOther);
            ShowSwitchToast("Only 1 vehicle available");
            return;
        }
        int n = static_cast<int>(list.size());
        targetPos = static_cast<std::size_t>((curPos + dir + n) % n);
    } else {
        targetPos = dir > 0 ? 0 : (list.size() - 1);
    }

    std::size_t targetIdx = list[targetPos];
    std::uintptr_t tm = Rd<std::uintptr_t>(machBeg + targetIdx * sizeof(void*));
    std::string label = PrettyMachineName(ReadGameString(tm + kMachineNameOff));
    DT_INFO("switcher: switching to machine #%zu '%s' (%zu/%zu; owned=%zu free=%zu skippedOther=%zu)",
            targetIdx, label.c_str(), targetPos + 1, list.size(), owned.size(), freeVeh.size(), skippedOther);
    g_enterMachine(g, targetIdx);
    ShowSwitchToast(label + " (" + std::to_string(targetPos + 1) + "/" + std::to_string(list.size()) + ")");
}

std::uint64_t FrameHook(std::uintptr_t game) {
    std::uint64_t r = g_origTicks();
    if (!g_cfg.enabled || !game) return r;

    static bool s_loggedOnce = false;
    if (!s_loggedOnce) {
        s_loggedOnce = true;
        DT_INFO("switcher: play-frame active (game=%p)", reinterpret_cast<void*>(game));
    }

    bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;

    bool down = (GetAsyncKeyState(int(g_cfg.key)) & 0x8000) != 0;
    bool prevDown = g_cfg.prevKey ? ((GetAsyncKeyState(int(g_cfg.prevKey)) & 0x8000) != 0) : false;

    // Ignore Alt+key (Alt+Tab) and Shift+Tab (Steam Overlay).
    bool ignoreMain = alt || (g_cfg.key == VK_TAB && shift);
    ULONGLONG now = GetTickCount64();
    if (down && !g_keyWasDown && !ignoreMain && IsGameWindowFocused()) {
        if (now - g_lastSwitchMs >= 250) {
            g_lastSwitchMs = now;
            int dir = (ctrl && !g_cfg.prevKey) ? -1 : 1;
            DoSwitch(game, dir);
        }
    } else if (prevDown && !g_prevWasDown && !alt && !ctrl && IsGameWindowFocused()) {
        if (now - g_lastSwitchMs >= 250) {
            g_lastSwitchMs = now;
            DoSwitch(game, -1);
        }
    }
    g_keyWasDown = down;
    g_prevWasDown = prevDown;
    return r;
}

std::uint8_t* FindPumpCall(dt::aob::Region text, std::string* why) {
    auto pat = dt::aob::ParsePattern(kPumpSig);
    auto hits = dt::aob::FindAll(text, *pat, 2);
    if (hits.size() != 1) {
        *why = "pump signature matched " + std::to_string(hits.size()) + " time(s)";
        return nullptr;
    }
    DWORD64 image = 0;
    auto* rf = RtlLookupFunctionEntry(DWORD64(reinterpret_cast<std::uintptr_t>(hits[0])), &image, nullptr);
    if (!rf) {
        *why = "pump has no unwind entry";
        return nullptr;
    }
    std::uint8_t* fn = reinterpret_cast<std::uint8_t*>(image + rf->BeginAddress);
    std::uint8_t* const end = text.base + text.size - 5;
    std::uint8_t* found = nullptr;
    int n = 0;
    for (std::uint8_t* q = text.base + 11; q && q <= end; ++q) {
        q = static_cast<std::uint8_t*>(std::memchr(q, 0xE8, std::size_t(end - q) + 1));
        if (!q) break;
        std::int32_t rel = 0, frame = 0;
        std::memcpy(&rel, q + 1, 4);
        if (q + 5 + rel != fn) continue;
        const std::uint8_t* m = q - 11;
        std::memcpy(&frame, m + 4, 4);
        if (m[0] == 0x48 && m[1] == 0x8B && m[2] == 0x8C && m[3] == 0x24 && frame >= 0x10000 &&
            (m[8] == 0x48 || m[8] == 0x4C) && m[9] == 0x89) {
            found = q;
            ++n;
        }
    }
    if (n != 1) {
        *why = "pump has " + std::to_string(n) + " call(s) from a play frame";
        return nullptr;
    }
    return found;
}

bool RedirectCallWithGameReg(std::uint8_t* call, std::uint8_t movRcxModRm, void* target, std::string* why) {
    std::uint8_t* stub = dt::aob::AllocNear(call);
    if (!stub) {
        *why = "no free page near the game's code";
        return false;
    }
    // mov rcx, <r12|r14|r15> (4C 89 <E1|F1|F9>); mov rax, target (48 B8 <u64>); jmp rax (FF E0)
    std::uint8_t code[15] = {0x4C, 0x89, movRcxModRm, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    auto addr = reinterpret_cast<std::uint64_t>(target);
    std::memcpy(code + 5, &addr, 8);
    std::memcpy(stub, code, sizeof code);
    FlushInstructionCache(GetCurrentProcess(), stub, sizeof code);

    std::int64_t rel = reinterpret_cast<std::int64_t>(stub) - reinterpret_cast<std::int64_t>(call + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) {
        *why = "stub out of rel32 range";
        return false;
    }
    std::int32_t r32 = static_cast<std::int32_t>(rel);
    if (!dt::aob::WriteCode(call + 1, &r32, 4)) {
        *why = "VirtualProtect failed";
        return false;
    }
    return true;
}

}  // namespace

void SwitcherInstall(const SwitcherConfig& cfg) {
    g_cfg = cfg;
    if (!cfg.enabled) {
        DT_INFO("switcher: disabled in dtclient.toml");
        return;
    }

    auto text = dt::aob::ModuleSection(nullptr, ".text");
    if (!text.base || text.size < 0x1000) {
        DT_WARN("switcher: .text section not found; off");
        return;
    }

    std::uint8_t* fn = nullptr;
    auto enterPatV2 = dt::aob::ParsePattern(kEnterSigV2);
    auto hitsV2 = dt::aob::FindAll(text, *enterPatV2, 2);
    if (hitsV2.size() == 1) {
        fn = hitsV2[0];
        // Build 27535554+ layout (machines = {ptr, count}):
        // +0x08: mov rax,[rcx+owner]; +0x0F: mov r8,[rcx+count]; +0x20: cmp [rcx+local],r9d
        // +0x32: mov rax,[rcx+machBeg]; +0x49: mov rax,[rcx+seated]; +0x93: mov rax,[rcx+meta]
        // +0x114: cmp [rbx+curMach],esi
        if (fn[0x32] != 0x48 || fn[0x33] != 0x8B || fn[0x34] != 0x81 ||
            fn[0x49] != 0x48 || fn[0x4A] != 0x8B || fn[0x4B] != 0x81 ||
            fn[0x93] != 0x48 || fn[0x94] != 0x8B || fn[0x95] != 0x81 ||
            fn[0x114] != 0x3B || fn[0x115] != 0xB3) {
            DT_WARN("switcher: EnterMachine v2 layout changed; off");
            return;
        }
        g_machIsCount = true;
        g_offOwner = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 0x0B));
        g_offMachEnd = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 0x12));
        g_offLocal = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 0x23));
        g_offMachBeg = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 0x35));
        g_offSeated = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 0x4C));
        g_offMeta = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 0x96));
        g_offCurMach = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 0x116));
        g_offMode = g_offCurMach + 4;
        g_enterMachine = reinterpret_cast<EnterFn>(fn);
    } else {
        auto enterPatV1 = dt::aob::ParsePattern(kEnterSigV1);
        auto hitsV1 = dt::aob::FindAll(text, *enterPatV1, 2);
        if (hitsV1.size() != 1) {
            DT_WARN("switcher: EnterMachine signature matched v2=%zu v1=%zu; off", hitsV2.size(), hitsV1.size());
            return;
        }
        fn = hitsV1[0];
        if (fn[0x54] != 0x48 || fn[0x55] != 0x8B || fn[0x56] != 0x81 ||
            fn[0x9E] != 0x48 || fn[0x9F] != 0x8B || fn[0xA0] != 0x81 ||
            fn[0x1A7] != 0x89 || fn[0x1A8] != 0xB3) {
            DT_WARN("switcher: EnterMachine v1 layout changed; off");
            return;
        }
        g_machIsCount = false;
        g_offOwner = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 14));
        g_offMachEnd = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 21));
        g_offMachBeg = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 32));
        g_offLocal = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 52));
        g_offSeated = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 0x57));
        g_offMeta = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 0xA1));
        g_offCurMach = Rd<std::uint32_t>(reinterpret_cast<std::uintptr_t>(fn + 0x1A9));
        g_offMode = g_offCurMach + 4;
        g_enterMachine = reinterpret_cast<EnterFn>(fn);
    }

    std::string why;
    std::uint8_t* call = FindPumpCall(text, &why);
    if (!call) {
        auto fallback = dt::aob::ParsePattern(kPumpCallSig);
        auto fbHits = dt::aob::FindAll(text, *fallback, 2);
        if (fbHits.size() == 1) {
            call = fbHits[0] + kPumpCallOffset;
        } else {
            DT_WARN("switcher: %s; off", why.c_str());
            return;
        }
    }

    // Determine which register holds Game* from `mov rdx, <reg>` (4C 89 xx) right before `call pump`.
    std::uint8_t movRcxModRm = 0xF9;  // default r15 -> rcx
    if (call[-3] == 0x4C && call[-2] == 0x89) {
        if (call[-1] == 0xF2) movRcxModRm = 0xF1;       // r14 -> rcx
        else if (call[-1] == 0xFA) movRcxModRm = 0xF9;  // r15 -> rcx
        else if (call[-1] == 0xE2) movRcxModRm = 0xE1;  // r12 -> rcx
        else if (call[-1] == 0xEA) movRcxModRm = 0xE9;  // r13 -> rcx
    }

    if (call[5] != 0xE9) {
        DT_WARN("switcher: expected jmp after pump call; off");
        return;
    }
    std::int32_t jmpRel = 0;
    std::memcpy(&jmpRel, call + 6, 4);
    std::uint8_t* loopPt = call + 10 + jmpRel;

    // Locate the unconditional play-frame SDL_GetTicksNS call (`E8 .. 48 89 C3 80 BC 24` or loopPt - 0x58).
    std::uint8_t* ticksCall = nullptr;
    for (int back = 0x18; back <= 0x68; ++back) {
        std::uint8_t* p = loopPt - back;
        if (p[0] == 0xE8 && p[5] == 0x48 && p[6] == 0x89 && p[7] == 0xC3 && p[8] == 0x80 && p[9] == 0xBC) {
            ticksCall = p;
            break;
        }
    }
    if (!ticksCall && (loopPt - 0x58)[0] == 0xE8) ticksCall = loopPt - 0x58;
    if (!ticksCall) {
        DT_WARN("switcher: play-frame tick call not found near loopPt; off");
        return;
    }

    std::int32_t ticksRel = 0;
    std::memcpy(&ticksRel, ticksCall + 1, 4);
    g_origTicks = reinterpret_cast<TicksFn>(ticksCall + 5 + ticksRel);

    if (!RedirectCallWithGameReg(ticksCall, movRcxModRm, reinterpret_cast<void*>(&FrameHook), &why)) {
        DT_WARN("switcher: could not hook play frame (%s); off", why.c_str());
        return;
    }

    std::string keysDesc = g_cfg.prevKey ? (g_cfg.keyName + " / " + g_cfg.prevKeyName)
                                         : (g_cfg.keyName + " / Ctrl+" + g_cfg.keyName);
    DT_INFO("switcher: ready (%s); EnterMachine at %p (mach +0x%llx, owner +0x%llx, seated +0x%llx)",
            keysDesc.c_str(), static_cast<void*>(fn), static_cast<unsigned long long>(g_offMachBeg),
            static_cast<unsigned long long>(g_offOwner), static_cast<unsigned long long>(g_offSeated));
}

}  // namespace dt::client
