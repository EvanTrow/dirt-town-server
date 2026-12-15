// Ban list: one SteamID64, IPv4 address, or IPv4 CIDR (a.b.c.d/prefix) per line in bans.txt, "#" starts a comment.
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>

#include "../common/log.h"
#include "server.h"

namespace dt::srv {

namespace {
struct CidrRule {
    std::uint32_t network = 0;  // host byte order
    std::uint32_t mask = 0;     // host byte order
};

std::mutex g_mu;
std::vector<std::string> g_lines;  // the file as written, comments included
std::set<std::uint64_t> g_ids;
std::set<std::uint32_t> g_ips;
std::vector<CidrRule> g_cidrs;

bool ParseCidr(const std::string& e, CidrRule* out) {
    auto slash = e.find('/');
    if (slash == std::string::npos) return false;
    auto ipPart = e.substr(0, slash);
    auto prefixPart = e.substr(slash + 1);
    if (ipPart.empty() || prefixPart.empty() || prefixPart[0] == '+' || prefixPart[0] == '-') return false;
    auto ep = ParseEndpoint(ipPart, 1);
    if (!ep || ipPart.find(':') != std::string::npos) return false;
    try {
        std::size_t used = 0;
        unsigned long prefix = std::stoul(prefixPart, &used);
        if (used != prefixPart.size() || prefix > 32) return false;
        std::uint32_t mask = (prefix == 0) ? 0u : (~0u << (32u - prefix));
        out->network = ep->ip & mask;
        out->mask = mask;
        return true;
    } catch (...) {
        return false;
    }
}

std::string Trim(const std::string& s) {
    auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Returns the entry part of a line ("" for comments and blanks).
std::string EntryOf(const std::string& line) { return Trim(line.substr(0, line.find('#'))); }

bool AddEntryLocked(const std::string& e) {
    CidrRule cidr;
    if (ParseCidr(e, &cidr)) {
        g_cidrs.push_back(cidr);
        return true;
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
            if ((ip & r.mask) == r.network) return true;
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

}  // namespace dt::srv
