// Ban list: one SteamID64, IPv4 address, or IPv4 CIDR (a.b.c.d/prefix) per line in bans.txt, "#" starts a comment.
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>

#include "../common/log.h"
#include "server.h"

namespace dt::srv {

namespace {
std::mutex g_mu;
std::vector<std::string> g_lines;  // the file as written, comments included
std::set<std::uint64_t> g_ids;
std::set<std::uint32_t> g_ips;
std::vector<Ipv4Cidr> g_cidrs;

std::string Trim(const std::string& s) {
    auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Returns the entry part of a line ("" for comments and blanks).
std::string EntryOf(const std::string& line) { return Trim(line.substr(0, line.find('#'))); }

bool AddEntryLocked(const std::string& e) {
    if (e.find('/') != std::string::npos) {
        if (auto cidr = ParseIpv4Cidr(e)) {
            g_cidrs.push_back(*cidr);
            return true;
        }
        return false;
    }
    if (auto ep = ParseEndpoint(e, 1)) {
        g_ips.insert(ep->ip);
        return true;
    }
    try {
        std::size_t used = 0;
        auto id = std::stoull(e, &used);
        if (used == e.size() && id) {
            g_ids.insert(id);
            return true;
        }
    } catch (...) {
    }
    return false;
}

void RebuildLocked() {
    g_ids.clear();
    g_ips.clear();
    g_cidrs.clear();
    for (auto& l : g_lines)
        if (auto e = EntryOf(l); !e.empty() && !AddEntryLocked(e)) DT_WARN("bans: cannot read entry '%s'", e.c_str());
}

void SaveLocked() {
    std::ofstream f(ResolvePath(Cfg().banFile), std::ios::trunc);
    for (auto& l : g_lines) f << l << "\n";
}
}  // namespace

void BansLoad() {
    std::lock_guard lk(g_mu);
    g_lines.clear();
    std::ifstream f(ResolvePath(Cfg().banFile));
    std::string line;
    while (std::getline(f, line)) g_lines.push_back(Trim(line));
    RebuildLocked();
    DT_INFO("bans: %zu SteamID(s), %zu address(es), %zu CIDR(s)", g_ids.size(), g_ips.size(), g_cidrs.size());
}

bool BansAdd(const std::string& entry, const std::string& note) {
    std::lock_guard lk(g_mu);
    if (!AddEntryLocked(entry)) return false;
    g_lines.push_back(note.empty() ? entry : entry + "  # " + note);
    SaveLocked();
    return true;
}

bool BansRemove(const std::string& entry) {
    std::lock_guard lk(g_mu);
    std::size_t before = g_lines.size();
    std::erase_if(g_lines, [&](const std::string& l) { return EntryOf(l) == entry; });
    if (g_lines.size() == before) return false;
    RebuildLocked();
    SaveLocked();
    return true;
}

bool BansMatch(std::uint64_t steamId, std::uint32_t ip) {
    std::lock_guard lk(g_mu);
    if ((steamId && g_ids.count(steamId)) || (ip && g_ips.count(ip))) return true;
    if (ip) {
        for (const auto& r : g_cidrs)
            if (r.Contains(ip)) return true;
    }
    return false;
}

std::vector<std::string> BansList() {
    std::lock_guard lk(g_mu);
    std::vector<std::string> out;
    for (auto& l : g_lines)
        if (!EntryOf(l).empty()) out.push_back(l);
    return out;
}

// ---- Whitelist (one SteamID64 or IPv4 per line in whitelist.txt) ---------------------------
namespace {
std::mutex g_wlMu;
bool g_wlEnabled = false;
std::vector<std::string> g_wlLines;
std::set<std::uint64_t> g_wlIds;
std::set<std::uint32_t> g_wlIps;

bool AddWlEntryLocked(const std::string& e) {
    if (auto ep = ParseEndpoint(e, 1)) {
        g_wlIps.insert(ep->ip);
        return true;
    }
    try {
        std::size_t used = 0;
        auto id = std::stoull(e, &used);
        if (used == e.size() && id) {
            g_wlIds.insert(id);
            return true;
        }
    } catch (...) {
    }
    return false;
}

void RebuildWlLocked() {
    g_wlIds.clear();
    g_wlIps.clear();
    for (auto& l : g_wlLines)
        if (auto e = EntryOf(l); !e.empty() && !AddWlEntryLocked(e))
            DT_WARN("whitelist: cannot read entry '%s'", e.c_str());
}

void SaveWlLocked() {
    std::ofstream f(ResolvePath(Cfg().whitelistFile), std::ios::trunc);
    for (auto& l : g_wlLines) f << l << "\n";
}
}  // namespace

void WhitelistLoad() {
    std::lock_guard lk(g_wlMu);
    g_wlEnabled = Cfg().whitelistEnabled;
    g_wlLines.clear();
    std::ifstream f(ResolvePath(Cfg().whitelistFile));
    std::string line;
    while (std::getline(f, line)) g_wlLines.push_back(Trim(line));
    RebuildWlLocked();
    DT_INFO("whitelist: %s (%zu SteamID(s), %zu address(es))", g_wlEnabled ? "ON" : "off", g_wlIds.size(),
            g_wlIps.size());
}

bool WhitelistEnabled() {
    std::lock_guard lk(g_wlMu);
    return g_wlEnabled;
}

void WhitelistSetEnabled(bool on) {
    std::lock_guard lk(g_wlMu);
    g_wlEnabled = on;
    Cfg().whitelistEnabled = on;
    DT_INFO("whitelist: switched %s", on ? "ON" : "off");
}

bool WhitelistAdd(const std::string& entry, const std::string& note) {
    std::lock_guard lk(g_wlMu);
    if (!AddWlEntryLocked(entry)) return false;
    g_wlLines.push_back(note.empty() ? entry : entry + "  # " + note);
    SaveWlLocked();
    return true;
}

bool WhitelistRemove(const std::string& entry) {
    std::lock_guard lk(g_wlMu);
    std::size_t before = g_wlLines.size();
    std::erase_if(g_wlLines, [&](const std::string& l) { return EntryOf(l) == entry; });
    if (g_wlLines.size() == before) return false;
    RebuildWlLocked();
    SaveWlLocked();
    return true;
}

bool WhitelistAllowed(std::uint64_t steamId, std::uint32_t ip) {
    std::lock_guard lk(g_wlMu);
    if (!g_wlEnabled) return true;
    return (steamId && g_wlIds.count(steamId)) || (ip && g_wlIps.count(ip));
}

std::vector<std::string> WhitelistList() {
    std::lock_guard lk(g_wlMu);
    std::vector<std::string> out;
    for (auto& l : g_wlLines)
        if (!EntryOf(l).empty()) out.push_back(l);
    return out;
}

}  // namespace dt::srv
