// Info responder for the server browser (protocol in common/info_proto.h).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "../common/filehash.h"
#include "../common/info_proto.h"
#include "../common/log.h"
#include "../common/modstate.h"
#include "server.h"

namespace dt::srv {

namespace {
std::atomic<bool> g_running{false};
SOCKET g_sock = INVALID_SOCKET;
std::thread g_thread;
std::mutex g_mu;
std::string g_site = "(not hosting yet)";
std::string g_dataHash;  // fingerprint of data.pack, empty until hashed
std::vector<std::string> g_mods;  // the Mod Manager's enabled mods, JSON-escaped; only with g_hasMods
bool g_hasMods = false;
std::thread g_hashThread;

// The mods the Dirt Town Mod Manager merged into this server's game folder, if it was used there
// (or its _ModCache\mod_manager_state.json was copied along with data.pack).
void ReadMods() {
    auto mods = ReadEnabledMods(Cfg().baseDir);
    std::lock_guard lk(g_mu);
    if (!mods) {
        DT_INFO("info: no Mod Manager state in %s; mods are compared by data.pack alone",
                ModStatePath(Cfg().baseDir).c_str());
        return;
    }
    g_mods.clear();
    for (auto& m : *mods) g_mods.push_back(JsonEscape(m));
    g_hasMods = true;
    if (mods->empty()) DT_INFO("info: Mod Manager state: no mods enabled");
    else DT_INFO("info: Mod Manager state: %zu mod(s) enabled: %s", mods->size(), JoinMods(*mods, 4096).c_str());
}

// Hashes data.pack once, off the game's start-up path. Players' client mods compare it with
// their own data.pack to tell them whether their mods match this server's.
void HashData() {
    ReadMods();
    std::string path = Cfg().baseDir + "data.pack";
    double t0 = NowS();
    auto h = HashFile(path);
    if (!h) {
        DT_WARN("info: cannot read %s to fingerprint it; the browser will not compare mods", path.c_str());
        return;
    }
    std::lock_guard lk(g_mu);
    g_dataHash = HashHex(*h);
    DT_INFO("info: data.pack fingerprint %s (%.1f s)", g_dataHash.c_str(), NowS() - t0);
}


std::string BuildJson() {
    const auto& c = Cfg();
    std::string data;
    std::vector<std::string> mods;
    bool hasMods;
    {
        std::lock_guard lk(g_mu);
        data = g_dataHash;
        mods = g_mods;
        hasMods = g_hasMods;
    }
    char buf[1200];
    std::snprintf(buf, sizeof buf,
                  "{\"name\":\"%s\",\"site\":\"%s\",\"players\":%d,\"cap\":%d,\"hosting\":%s,\"id\":\"%llu\","
                  "\"build\":%d,\"beta\":\"%s\",\"shim\":\"%s\",\"data\":\"%s\"}",
                  JsonEscape(c.name.substr(0, 64)).c_str(), JsonEscape(QuerySite().substr(0, 64)).c_str(),
                  NetPlayerCount(), CurrentCap() - 1, NetIsHosting() ? "true" : "false", ServerSteamId(), c.buildId,
                  JsonEscape(c.betaName.substr(0, 32)).c_str(), kShimVersion, data.c_str());
    std::string json = buf;
    if (hasMods && json.back() == '}') {
        // As many whole names as fit; modcount tells the browser when some were left out.
        std::string tail = "\",\"modcount\":" + std::to_string(mods.size()) + "}";
        std::size_t used = 8 + json.size() - 1 + std::strlen(",\"mods\":\"") + tail.size();
        std::size_t room = used < info::kMaxResponse ? info::kMaxResponse - used : 0;
        json.pop_back();
        json += ",\"mods\":\"" + JoinMods(mods, room) + tail;
    }
    return json;
}

void Loop() {
    // Simple per-address rate limit: at most 20 answers per address per 10 s.
    std::map<std::uint32_t, std::pair<double, int>> recent;
    char req[info::kRequestSize + 64];
    while (g_running) {
        sockaddr_in from{};
        int fromLen = sizeof from;
        int n = recvfrom(g_sock, req, sizeof req, 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n == SOCKET_ERROR) {
            if (!g_running) break;
            continue;
        }
        if (n < int(info::kRequestSize) || std::memcmp(req, info::kRequestMagic, 4) != 0) continue;
        double now = NowS();
        auto& [since, count] = recent[from.sin_addr.s_addr];
        if (now - since > 10) {
            since = now;
            count = 0;
        }
        if (++count > 20) continue;
        if (recent.size() > 4096) recent.clear();

        std::string json = BuildJson();
        std::string resp(info::kResponseMagic, 4);
        resp.append(req + 4, 4);  // nonce
        resp += json;
        if (resp.size() > info::kMaxResponse) resp.resize(info::kMaxResponse);
        sendto(g_sock, resp.data(), int(resp.size()), 0, reinterpret_cast<sockaddr*>(&from), fromLen);
    }
}
}  // namespace

std::string JsonEscape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\u%04x", c);
                    o += b;
                } else {
                    o += char(c);
                }
        }
    }
    return o;
}

void QuerySetSite(const std::string& site) {
    std::lock_guard lk(g_mu);
    g_site = site;
}

std::string QuerySite() {
    std::lock_guard lk(g_mu);
    return g_site;
}

void QueryStart() {
    const auto& c = Cfg();
    if (c.infoPort <= 0) return;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(u_short(c.infoPort));
    auto bindEp = ParseEndpoint(c.bindIp, 1);
    a.sin_addr.s_addr = htonl(bindEp ? bindEp->ip : INADDR_ANY);
    if (bind(g_sock, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        DT_ERROR("info: cannot bind UDP %s:%d (error %d)", c.bindIp.c_str(), c.infoPort, WSAGetLastError());
        closesocket(g_sock);
        g_sock = INVALID_SOCKET;
        return;
    }
    g_running = true;
    g_thread = std::thread(Loop);
    g_hashThread = std::thread(HashData);
    DT_INFO("info: answering server-browser queries on UDP %d", c.infoPort);
}

void QueryStop() {
    if (!g_running) return;
    g_running = false;
    closesocket(g_sock);
    g_sock = INVALID_SOCKET;
    if (g_thread.joinable()) g_thread.join();
    if (g_hashThread.joinable()) g_hashThread.join();
}

}  // namespace dt::srv
