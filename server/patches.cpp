// Code patches against dirttown.exe. Each one checks its signature first and switches itself off,
// naming the game build, when the signature is missing. The shim's core (fake Steam and GNS
// networking) needs no patch, so a game update degrades features instead of breaking the server.
#include <windows.h>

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
constexpr const char* kCapSig = "48 8D 84 24 ?? ?? 00 00 48 89 44 24 ?? 41 83 F8 03 0F 8F ?? ?? ?? ??";
constexpr int kCapImmOffset = 16;
constexpr int kGameCap = 4;
constexpr int kMaxCap = 8;  // the link mask is 8 bits ("linked 0x%02x"); arrays past 8 are unproven

std::mutex g_mu;
std::uint8_t* g_capSite = nullptr;
int g_cap = kGameCap;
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

void PatchesApply() {
    std::string detail;
    int want = Cfg().playerCap;
    if (want != kGameCap) {
        if (!PatchSetCap(want, &detail)) DT_ERROR("patch player_cap off: %s", detail.c_str());
    } else {
        std::lock_guard lk(g_mu);
        SetStatus("player_cap", false, "game default 4; the hidden server takes one seat");
    }
    std::lock_guard lk(g_mu);
    SetStatus("hide_server", false, "waits on RE ledger Q6 (how player 0's figure spawns)");
    SetStatus("autosave", false, "waits on RE ledger Q5 (the save routine)");
    SetStatus("auto_host_call", false, "waits on RE ledger Q4; [autohost] input script used instead");
}

std::vector<PatchStatus> PatchesStatus() {
    std::lock_guard lk(g_mu);
    return g_status;
}

}  // namespace dt::srv
