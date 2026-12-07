#include "serverlist.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <random>

#include "../common/version.h"

#include "../common/info_proto.h"
#include "../common/toml_lite.h"

namespace dt::client {

std::optional<Endpoint> ResolveAddress(const std::string& raw) {
    std::string address = raw;
    while (!address.empty() && std::isspace(static_cast<unsigned char>(address.back()))) address.pop_back();
    while (!address.empty() && std::isspace(static_cast<unsigned char>(address.front()))) address.erase(0, 1);
    if (address.empty()) return std::nullopt;
    if (auto ep = ParseServerRef(address, kDefaultGamePort)) return ep;  // IP, IP:port or server ID
    std::string host = address;
    std::uint16_t port = kDefaultGamePort;
    if (auto c = address.rfind(':'); c != std::string::npos) {
        host = address.substr(0, c);
        int p = std::atoi(address.c_str() + c + 1);
        if (p <= 0 || p > 65535) return std::nullopt;
        port = std::uint16_t(p);
    }
    if (host.empty()) return std::nullopt;
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return std::nullopt;
    auto sin = reinterpret_cast<sockaddr_in*>(res->ai_addr);
    Endpoint ep{ntohl(sin->sin_addr.s_addr), port};
    freeaddrinfo(res);
    return ep;
}

std::vector<ServerEntry> LoadServers(const std::string& path) {
    std::vector<ServerEntry> out;
    std::string err;
    auto doc = toml::ParseFile(path, &err);
    if (!doc) return out;
    auto it = doc->arrays.find("server");
    if (it == doc->arrays.end()) return out;
    for (auto& t : it->second) {
        ServerEntry s;
        s.label = t.GetString("name");
        s.address = t.GetString("address");
        s.infoPort = int(t.GetInt("info_port", 0));
        if (!s.address.empty()) out.push_back(s);
    }
    return out;
}

namespace {
std::string TomlQuote(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (c == '\n' || c == '\r') continue;
        o += c;
    }
    return o + "\"";
}
}  // namespace

bool SaveServers(const std::string& path, const std::vector<ServerEntry>& servers) {
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc | std::ios::binary);
        if (!f) return false;
        f << "# Servers in the in-game browser (dtclient, F7). The browser writes this file.\n"
             "# address is host:port of the game port; info_port defaults to port + 1.\n";
        for (auto& s : servers) {
            f << "\n[[server]]\n";
            if (!s.label.empty()) f << "name = " << TomlQuote(s.label) << "\n";
            f << "address = " << TomlQuote(s.address) << "\n";
            if (s.infoPort) f << "info_port = " << s.infoPort << "\n";
        }
        if (!f) return false;
    }
    return MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

std::string JsonField(const std::string& json, const char* key) {
    std::string pat = std::string("\"") + key + "\":";
    auto p = json.find(pat);
    if (p == std::string::npos) return "";
    p += pat.size();
    while (p < json.size() && json[p] == ' ') ++p;
    if (p >= json.size()) return "";
    std::string out;
    if (json[p] != '"') {
        while (p < json.size() && json[p] != ',' && json[p] != '}') out += json[p++];
        return out;
    }
    for (++p; p < json.size() && json[p] != '"'; ++p) {
        if (json[p] != '\\' || p + 1 >= json.size()) {
            out += json[p];
            continue;
        }
        char e = json[++p];
        switch (e) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': break;
            case 'u':  // the server escapes only control characters this way
                p += 4;
                break;
            default: out += e;
        }
    }
    return out;
}

void QueryServers(std::vector<ServerEntry>& servers, int timeoutMs) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        for (auto& sv : servers) sv.status = "no network";
        return;
    }
    std::mt19937 rng{std::random_device{}()};
    std::map<std::uint32_t, std::size_t> byNonce;
    std::map<std::size_t, std::chrono::steady_clock::time_point> sentAt;
    for (std::size_t i = 0; i < servers.size(); ++i) {
        auto& sv = servers[i];
        sv.ep = ResolveAddress(sv.address);
        sv.answered = sv.hosting = false;
        sv.version.clear();
        sv.versionOk = true;
        sv.status = sv.ep ? "no answer" : "address not found";
        sv.players = sv.cap = sv.pingMs = -1;
        if (!sv.ep) continue;
        std::uint32_t nonce = rng();
        byNonce[nonce] = i;
        char req[info::kRequestSize] = {};
        std::memcpy(req, info::kRequestMagic, 4);
        std::memcpy(req + 4, &nonce, 4);
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = htonl(sv.ep->ip);
        to.sin_port = htons(u_short(sv.infoPort ? sv.infoPort : sv.ep->port + 1));
        sentAt[i] = std::chrono::steady_clock::now();
        sendto(s, req, sizeof req, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!byNonce.empty() && std::chrono::steady_clock::now() < deadline) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s, &rd);
        timeval tv{0, 100000};
        if (select(0, &rd, nullptr, nullptr, &tv) <= 0) continue;
        char buf[info::kMaxResponse + 16];
        int n = recv(s, buf, sizeof buf, 0);
        if (n < 8 || std::memcmp(buf, info::kResponseMagic, 4) != 0) continue;
        std::uint32_t nonce;
        std::memcpy(&nonce, buf + 4, 4);
        auto it = byNonce.find(nonce);
        if (it == byNonce.end()) continue;
        auto& sv = servers[it->second];
        sv.pingMs = int(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                              sentAt[it->second])
                            .count());
        std::string json(buf + 8, std::size_t(n - 8));
        sv.answered = true;
        sv.name = JsonField(json, "name");
        sv.site = JsonField(json, "site");
        sv.players = std::atoi(JsonField(json, "players").c_str());
        sv.cap = std::atoi(JsonField(json, "cap").c_str());
        sv.hosting = JsonField(json, "hosting") == "true";
        sv.version = JsonField(json, "shim");
        sv.versionOk = sv.version == dt::kVersion;
        sv.status = !sv.versionOk ? "needs dtclient " + (sv.version.empty() ? std::string("?") : sv.version)
                    : sv.hosting  ? "open"
                                  : "starting";
        byNonce.erase(it);
    }
    closesocket(s);
}

}  // namespace dt::client
