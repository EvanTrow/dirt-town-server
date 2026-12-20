// The networking half of the replacement steam_api64.dll.
//
// ISteamNetworkingSockets and ISteamNetworkingUtils are forwarded to open-source
// GameNetworkingSockets (GNS), loaded at run time from GameNetworkingSockets.dll. GNS exports the
// same flat functions as Steam, so the shim needs no GNS headers or import library and a GNS
// build can be swapped without rebuilding the shim.
//
// What the shim changes on the way through:
// - CreateListenSocketP2P becomes CreateListenSocketIP on the configured port.
// - Every connection status callback passes through OnStatus first. It refuses banned players,
//   gives players known only by address a marker SteamID, and records the connection.
// - ReceiveMessagesOnConnection strips side-channel frames (see common/sidechannel.h).
// - ConnectP2P on the server cannot reach a player, so it fails cleanly and asynchronously.
// - Kicks close the GNS connection and hand the game the same "closed by peer" event a player
//   leaving would produce.
#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <regex>
#include <string>
#include <vector>

#include "../common/log.h"
#include "../common/sidechannel.h"
#include "../common/version.h"
#include "server.h"

using namespace dt::steam;
namespace srv = dt::srv;

#define DT_EXPORT extern "C" __declspec(dllexport)

namespace {

struct Gns {
    HMODULE mod = nullptr;
    void* sockets = nullptr;
    void* utils = nullptr;

    bool (*Init)(const SteamNetworkingIdentity*, char* errMsg) = nullptr;
    void (*Kill)() = nullptr;
    HSteamListenSocket (*CreateListenSocketIP)(void*, const SteamNetworkingIPAddr*, int,
                                               const SteamNetworkingConfigValue_t*) = nullptr;
    EResult (*AcceptConnection)(void*, HSteamNetConnection) = nullptr;
    bool (*CloseConnection)(void*, HSteamNetConnection, int, const char*, bool) = nullptr;
    bool (*CloseListenSocket)(void*, HSteamListenSocket) = nullptr;
    void (*SendMessages)(void*, int, SteamNetworkingMessage_t* const*, int64*) = nullptr;
    EResult (*SendMessageToConnection)(void*, HSteamNetConnection, const void*, uint32, int, int64*) = nullptr;
    int (*ReceiveMessagesOnConnection)(void*, HSteamNetConnection, SteamNetworkingMessage_t**, int) = nullptr;
    bool (*GetConnectionInfo)(void*, HSteamNetConnection, SteamNetConnectionInfo_t*) = nullptr;
    EResult (*GetConnectionRealTimeStatus)(void*, HSteamNetConnection, SteamNetConnectionRealTimeStatus_t*, int,
                                           SteamNetConnectionRealTimeLaneStatus_t*) = nullptr;
    int (*GetDetailedConnectionStatus)(void*, HSteamNetConnection, char*, int) = nullptr;
    EResult (*ConfigureConnectionLanes)(void*, HSteamNetConnection, int, const int*, const uint16*) = nullptr;
    void (*RunCallbacks)(void*) = nullptr;
    SteamNetworkingMessage_t* (*AllocateMessage)(void*, int) = nullptr;
    bool (*SetGlobalConfigValueInt32)(void*, int, int32) = nullptr;
    bool (*SetGlobalCallback)(void*, FnSteamNetConnectionStatusChanged) = nullptr;
    bool (*SetDebugOutputFunction)(void*, int, void (*)(int, const char*)) = nullptr;
};
Gns g;
bool g_ok = false;

struct Conn {
    HSteamNetConnection h = 0;
    uint64 gameId = 0;  // the SteamID the game sees for this player
    SteamNetConnectionInfo_t lastInfo{};
    std::string name, modVersion;
    bool modHello = false;
    bool gameKnows = false;   // the game has been told about this connection
    bool fake = false;        // synthetic connection from a server-side ConnectP2P
    bool closedByUs = false;  // closed by a kick; the game's later CloseConnection is a no-op
    bool kickPending = false;
    double kickAt = 0;
    std::string kickReason;
    double since = 0;
    double lastChatAt = -10.0;
};

std::recursive_mutex g_mu;
std::map<HSteamNetConnection, Conn> g_conns;
std::deque<SteamNetConnectionStatusChangedCallback_t> g_synthetic;
FnSteamNetConnectionStatusChanged g_gameCallback = nullptr;
HSteamListenSocket g_listen = 0;
HSteamNetConnection g_nextFake = 0xD7000001;
std::string g_motd;

// ---- loading GNS ----

std::vector<std::string> ExportNames(HMODULE mod) {
    std::vector<std::string> names;
    auto base = reinterpret_cast<std::uint8_t*>(mod);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir.VirtualAddress) return names;
    auto exp = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
    auto nameRvas = reinterpret_cast<DWORD*>(base + exp->AddressOfNames);
    for (DWORD i = 0; i < exp->NumberOfNames; ++i) names.emplace_back(reinterpret_cast<char*>(base + nameRvas[i]));
    return names;
}

template <class F>
bool Bind(F& fn, const char* name, std::string* missing) {
    fn = reinterpret_cast<F>(GetProcAddress(g.mod, name));
    if (!fn) {
        if (!missing->empty()) *missing += ", ";
        *missing += name;
    }
    return fn != nullptr;
}

void* FindAccessor(const std::vector<std::string>& names, const std::regex& re) {
    for (const auto& n : names)
        if (std::regex_match(n, re)) {
            auto fn = reinterpret_cast<void* (*)()>(GetProcAddress(g.mod, n.c_str()));
            if (fn) {
                DT_INFO("gns: interface accessor %s", n.c_str());
                return fn();
            }
        }
    return nullptr;
}

void GnsDebugOutput(int type, const char* msg) {
    if (type <= 2) DT_ERROR("gns: %s", msg);
    else if (type <= 4) DT_WARN("gns: %s", msg);
    else DT_INFO("gns: %s", msg);
}

// ---- helpers ----

double Now() { return srv::NowS(); }

uint64 GameIdFor(const SteamNetConnectionInfo_t& info) {
    uint64 id = info.m_identityRemote.GetSteamID64();
    if (id) return id;
    if (!srv::Cfg().mapAddressOnlyPlayers) return 0;
    dt::Endpoint ep{info.m_addrRemote.GetIPv4(), info.m_addrRemote.m_port};
    if (!ep.ip) return 0;
    return dt::EncodeId(dt::IdKind::AddressOnlyPeer, ep);
}

void RewriteIdentity(SteamNetworkingIdentity& ident, uint64 gameId) {
    if (gameId && ident.GetSteamID64() != gameId) ident.SetSteamID64(gameId);
}

void SendFrame(HSteamNetConnection h, const dt::sc::Frame& f) {
    if (!g_ok) return;
    auto bytes = dt::sc::Encode(f);
    g.SendMessageToConnection(g.sockets, h, bytes.data(), uint32(bytes.size()), k_nSteamNetworkingSend_Reliable,
                              nullptr);
}

void QueueSynthetic(const Conn& c, ESteamNetworkingConnectionState state, int endReason, const std::string& debug) {
    SteamNetConnectionStatusChangedCallback_t cb{};
    cb.m_hConn = c.h;
    cb.m_info = c.lastInfo;
    cb.m_eOldState = ESteamNetworkingConnectionState(c.lastInfo.m_eState);
    cb.m_info.m_eState = state;
    cb.m_info.m_eEndReason = endReason;
    strncpy_s(cb.m_info.m_szEndDebug, debug.c_str(), _TRUNCATE);
    g_synthetic.push_back(cb);
}

void HandleFrame(Conn& c, const dt::sc::Frame& f) {
    using dt::sc::Type;
    if (f.type == Type::Hello) {
        c.modHello = true;
        c.name = f.fields.size() > 0 ? f.fields[0] : "";
        c.modVersion = f.fields.size() > 1 ? f.fields[1] : "";
        DT_INFO("net: connection %u is '%s' (dtclient %s)", c.h, c.name.c_str(), c.modVersion.c_str());
        if (c.modVersion != dt::kVersion) {
            // Every dtclient shows a kick's reason, so an older one still tells its player why.
            std::string reason = "this server needs dtclient " + std::string(dt::kVersion) + " and you have " +
                                 (c.modVersion.empty() ? std::string("an unknown version") : c.modVersion) + ". ";
            reason += !c.modVersion.empty() && dt::CompareVersions(c.modVersion, dt::kVersion) < 0
                          ? "Update the client mod: " + std::string(dt::kReleasesUrl)
                          : "Install dtclient " + std::string(dt::kVersion) + " from " + dt::kReleasesUrl;
            DT_INFO("net: turning away connection %u ('%s'): dtclient %s, the server is %s", c.h, c.name.c_str(),
                    c.modVersion.c_str(), dt::kVersion);
            srv::NetKick(c.h, reason);
            return;
        }
        SendFrame(c.h, {Type::Welcome, {srv::Cfg().name, g_motd, srv::HideApplied() ? "1" : "0", srv::Cfg().chatPrefix}});
    } else if (f.type == Type::Chat) {
        if (!c.modHello || c.closedByUs) return;
        double now = Now();
        if (now - c.lastChatAt < 0.5) return;  // basic flood guard
        std::string raw = f.fields.empty() ? "" : f.fields[0];
        std::string clean;
        clean.reserve(std::min<std::size_t>(raw.size(), 240));
        for (unsigned char ch : raw) {
            if (clean.size() >= 240) break;
            if (ch == '\r' || ch == '\n' || ch == '\t') clean.push_back(' ');
            else if (ch >= 0x20) clean.push_back(char(ch));
        }
        std::size_t a = clean.find_first_not_of(' ');
        if (a == std::string::npos) return;
        std::size_t b = clean.find_last_not_of(' ');
        clean = clean.substr(a, b - a + 1);
        if (clean.empty()) return;
        c.lastChatAt = now;
        std::string sender = c.name.empty() ? "Player" : c.name;
        srv::NetBroadcastChat(sender, clean);
    } else {
        DT_WARN("net: connection %u sent side-channel frame type %d, ignored", c.h, int(f.type));
    }
}

// Every GNS status change comes through here, on the game thread, inside RunCallbacks.
void OnStatus(SteamNetConnectionStatusChangedCallback_t* cb) {
    std::lock_guard lk(g_mu);
    auto& info = cb->m_info;
    const auto state = ESteamNetworkingConnectionState(info.m_eState);
    auto it = g_conns.find(cb->m_hConn);

    if (it == g_conns.end()) {
        if (state != k_ESteamNetworkingConnectionState_Connecting) return;  // already forgotten
        Conn c;
        c.h = cb->m_hConn;
        c.gameId = GameIdFor(info);
        c.since = Now();
        c.lastInfo = info;
        std::string addr = dt::FormatEndpoint({info.m_addrRemote.GetIPv4(), info.m_addrRemote.m_port});
        if (srv::BansMatch(c.gameId, info.m_addrRemote.GetIPv4())) {
            DT_INFO("net: refused banned %s (%llu)", addr.c_str(), c.gameId);
            g.CloseConnection(g.sockets, c.h, k_ESteamNetConnectionEnd_App_Min + 2, "banned", false);
            return;
        }
        if (!srv::WhitelistAllowed(c.gameId, info.m_addrRemote.GetIPv4())) {
            DT_INFO("net: refused non-whitelisted %s (%llu)", addr.c_str(), c.gameId);
            g.CloseConnection(g.sockets, c.h, k_ESteamNetConnectionEnd_App_Min + 2, "not whitelisted", false);
            return;
        }
        DT_INFO("net: %s is connecting as %llu (connection %u, identity type %d)", addr.c_str(), c.gameId, c.h,
                int(info.m_identityRemote.m_eType));
        it = g_conns.emplace(c.h, c).first;
    }
    Conn& c = it->second;
    c.lastInfo = info;
    if (c.closedByUs) return;

    if (state == k_ESteamNetworkingConnectionState_ClosedByPeer ||
        state == k_ESteamNetworkingConnectionState_ProblemDetectedLocally)
        DT_INFO("net: connection %u ('%s') ended: %d %s", c.h, c.name.c_str(), info.m_eEndReason, info.m_szEndDebug);

    RewriteIdentity(info.m_identityRemote, c.gameId);
    if (state == k_ESteamNetworkingConnectionState_None) {
        g_conns.erase(it);
    } else {
        c.gameKnows = true;
    }
    if (g_gameCallback) g_gameCallback(cb);
}

}  // namespace

namespace dt::srv {

bool NetInit(std::string* error) {
    const auto& cfg = dt::srv::Cfg();
    std::string path = ResolvePath(cfg.gnsDll);
    // Let GNS find its own dependencies (protobuf, crypto) next to it.
    g.mod = LoadLibraryExA(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g.mod) {
        *error = "cannot load " + path + " (error " + std::to_string(GetLastError()) +
                 "); build or copy GameNetworkingSockets.dll and its DLLs into the game folder";
        return false;
    }
    std::string missing;
    Bind(g.Init, "GameNetworkingSockets_Init", &missing);
    Bind(g.Kill, "GameNetworkingSockets_Kill", &missing);
    Bind(g.CreateListenSocketIP, "SteamAPI_ISteamNetworkingSockets_CreateListenSocketIP", &missing);
    Bind(g.AcceptConnection, "SteamAPI_ISteamNetworkingSockets_AcceptConnection", &missing);
    Bind(g.CloseConnection, "SteamAPI_ISteamNetworkingSockets_CloseConnection", &missing);
    Bind(g.CloseListenSocket, "SteamAPI_ISteamNetworkingSockets_CloseListenSocket", &missing);
    Bind(g.SendMessages, "SteamAPI_ISteamNetworkingSockets_SendMessages", &missing);
    Bind(g.SendMessageToConnection, "SteamAPI_ISteamNetworkingSockets_SendMessageToConnection", &missing);
    Bind(g.ReceiveMessagesOnConnection, "SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnConnection", &missing);
    Bind(g.GetConnectionInfo, "SteamAPI_ISteamNetworkingSockets_GetConnectionInfo", &missing);
    Bind(g.GetConnectionRealTimeStatus, "SteamAPI_ISteamNetworkingSockets_GetConnectionRealTimeStatus", &missing);
    Bind(g.GetDetailedConnectionStatus, "SteamAPI_ISteamNetworkingSockets_GetDetailedConnectionStatus", &missing);
    Bind(g.ConfigureConnectionLanes, "SteamAPI_ISteamNetworkingSockets_ConfigureConnectionLanes", &missing);
    Bind(g.RunCallbacks, "SteamAPI_ISteamNetworkingSockets_RunCallbacks", &missing);
    Bind(g.AllocateMessage, "SteamAPI_ISteamNetworkingUtils_AllocateMessage", &missing);
    Bind(g.SetGlobalConfigValueInt32, "SteamAPI_ISteamNetworkingUtils_SetGlobalConfigValueInt32", &missing);
    Bind(g.SetGlobalCallback, "SteamAPI_ISteamNetworkingUtils_SetGlobalCallback_SteamNetConnectionStatusChanged",
         &missing);
    g.SetDebugOutputFunction = reinterpret_cast<decltype(g.SetDebugOutputFunction)>(
        GetProcAddress(g.mod, "SteamAPI_ISteamNetworkingUtils_SetDebugOutputFunction"));
    if (!missing.empty()) {
        *error = path + " lacks: " + missing;
        return false;
    }

    // Steam clients present certs bound to the game's AppID. Stock open-source GNS has no AppID
    // (0) and refuses them all ("Cert is not authorized for appid 0"), so it needs the setter
    // added by deploy/vcpkg/ports/gamenetworkingsockets.
    auto setAppId = reinterpret_cast<void (*)(uint32)>(GetProcAddress(g.mod, "GameNetworkingSockets_SetAppID"));
    if (setAppId) {
        setAppId(cfg.appId);
    } else {
        DT_WARN("gns: %s has no GameNetworkingSockets_SetAppID, so it will refuse every Steam client; "
                "build GNS from the overlay port in deploy/vcpkg/ports (runbook)", path.c_str());
    }

    SteamNetworkingErrMsg err = {};
    if (!g.Init(nullptr, err)) {
        *error = std::string("GameNetworkingSockets_Init failed: ") + err;
        return false;
    }
    auto names = ExportNames(g.mod);
    g.sockets = FindAccessor(names, std::regex("SteamAPI_SteamNetworkingSockets_(SteamAPI_)?v\\d+|SteamNetworkingSockets_LibV\\d+"));
    g.utils = FindAccessor(names, std::regex("SteamAPI_SteamNetworkingUtils_(SteamAPI_)?v\\d+|SteamNetworkingUtils_LibV\\d+"));
    if (!g.sockets || !g.utils) {
        *error = "no ISteamNetworkingSockets/Utils accessor among the GNS exports";
        return false;
    }
    if (g.SetDebugOutputFunction) g.SetDebugOutputFunction(g.utils, 4 /* Warning */, GnsDebugOutput);
    g.SetGlobalCallback(g.utils, OnStatus);
    g.SetGlobalConfigValueInt32(g.utils, k_ESteamNetworkingConfig_IP_AllowWithoutAuth, 2);
    g.SetGlobalConfigValueInt32(g.utils, k_ESteamNetworkingConfig_TimeoutInitial, cfg.connectTimeoutMs);
    g.SetGlobalConfigValueInt32(g.utils, k_ESteamNetworkingConfig_TimeoutConnected, cfg.connectedTimeoutMs);
    if (cfg.sendBufferSize > 0)
        g.SetGlobalConfigValueInt32(g.utils, k_ESteamNetworkingConfig_SendBufferSize, cfg.sendBufferSize);
    if (cfg.sendRateMin > 0)
        g.SetGlobalConfigValueInt32(g.utils, k_ESteamNetworkingConfig_SendRateMin, cfg.sendRateMin);
    if (cfg.sendRateMax > 0)
        g.SetGlobalConfigValueInt32(g.utils, k_ESteamNetworkingConfig_SendRateMax, cfg.sendRateMax);
    if (cfg.nagleTimeUs >= 0)
        g.SetGlobalConfigValueInt32(g.utils, k_ESteamNetworkingConfig_NagleTime, cfg.nagleTimeUs);
    if (cfg.sendBufferSize > 0 || cfg.sendRateMin > 0 || cfg.sendRateMax > 0 || cfg.nagleTimeUs >= 0) {
        DT_INFO("gns: tuning send_rate=%d..%d B/s send_buf=%d B nagle=%d us",
                cfg.sendRateMin, cfg.sendRateMax, cfg.sendBufferSize, cfg.nagleTimeUs);
    }
    g_motd = cfg.motd;
    g_ok = true;
    DT_INFO("gns: loaded %s%s", path.c_str(), setAppId ? "" : " (unpatched: Steam clients will be refused)");
    return true;
}

void NetShutdown() {
    if (!g_ok) return;
    std::lock_guard lk(g_mu);
    for (auto& [h, c] : g_conns)
        if (!c.fake && !c.closedByUs) g.CloseConnection(g.sockets, h, k_ESteamNetConnectionEnd_App_Min, "server stopped", true);
    g_conns.clear();
    g.Kill();
    g_ok = false;
}

bool NetAvailable() { return g_ok; }
bool NetIsHosting() { return g_listen != 0; }

std::vector<PlayerRow> NetPlayers() {
    std::lock_guard lk(g_mu);
    std::vector<PlayerRow> rows;
    for (auto& [h, c] : g_conns) {
        if (c.fake || c.closedByUs) continue;
        PlayerRow r;
        r.conn = h;
        r.steamId = c.gameId;
        r.address = FormatEndpoint({c.lastInfo.m_addrRemote.GetIPv4(), c.lastInfo.m_addrRemote.m_port});
        r.name = c.name;
        r.modVersion = c.modVersion;
        r.state = c.lastInfo.m_eState;
        r.connectedS = Now() - c.since;
        r.gameAccepted = c.lastInfo.m_eState == k_ESteamNetworkingConnectionState_Connected;
        SteamNetConnectionRealTimeStatus_t st{};
        if (g_ok && g.GetConnectionRealTimeStatus(g.sockets, h, &st, 0, nullptr) == k_EResultOK) {
            r.pingMs = st.m_nPing;
            r.quality = st.m_flConnectionQualityLocal;
        }
        rows.push_back(r);
    }
    return rows;
}

int NetPlayerCount() {
    std::lock_guard lk(g_mu);
    int n = 0;
    for (auto& [h, c] : g_conns)
        if (!c.fake && !c.closedByUs && c.lastInfo.m_eState == k_ESteamNetworkingConnectionState_Connected) ++n;
    return n;
}

bool NetKick(HSteamNetConnection h, const std::string& reason) {
    std::lock_guard lk(g_mu);
    auto it = g_conns.find(h);
    if (it == g_conns.end() || it->second.fake || it->second.closedByUs) return false;
    Conn& c = it->second;
    if (c.modHello) SendFrame(h, {dt::sc::Type::Kick, {reason}});
    c.kickPending = true;
    c.kickReason = reason;
    c.kickAt = Now() + 0.5;  // let the reason reach the mod first
    return true;
}

void NetSay(const std::string& text) {
    std::lock_guard lk(g_mu);
    int n = 0;
    for (auto& [h, c] : g_conns)
        if (c.modHello && !c.closedByUs) {
            SendFrame(h, {dt::sc::Type::Say, {text}});
            ++n;
        }
    DT_INFO("say (%d player(s) with dtclient): %s", n, text.c_str());
}

void NetBroadcastChat(const std::string& sender, const std::string& text) {
    std::lock_guard lk(g_mu);
    for (auto& [h, c] : g_conns)
        if (c.modHello && !c.closedByUs) SendFrame(h, {dt::sc::Type::Chat, {sender, text}});
    DT_INFO("chat: <%s> %s", sender.c_str(), text.c_str());
}

void NetBroadcastShutdown(int seconds, const std::string& text) {
    std::lock_guard lk(g_mu);
    for (auto& [h, c] : g_conns)
        if (c.modHello && !c.closedByUs) SendFrame(h, {dt::sc::Type::Shutdown, {std::to_string(seconds), text}});
}

void NetSetMotd(const std::string& motd) {
    std::lock_guard lk(g_mu);
    g_motd = motd;
}

void NetTick() {
    std::lock_guard lk(g_mu);
    double now = Now();
    for (auto& [h, c] : g_conns) {
        if (!c.kickPending || now < c.kickAt) continue;
        c.kickPending = false;
        c.closedByUs = true;
        if (g_ok) g.CloseConnection(g.sockets, h, k_ESteamNetConnectionEnd_App_Min + 1, c.kickReason.c_str(), true);
        DT_INFO("net: kicked connection %u ('%s'): %s", h, c.name.c_str(), c.kickReason.c_str());
        if (c.gameKnows) QueueSynthetic(c, k_ESteamNetworkingConnectionState_ClosedByPeer,
                                        k_ESteamNetConnectionEnd_App_Min + 1, "kicked: " + c.kickReason);
    }
}

}  // namespace dt::srv

// ---- exports: ISteamNetworkingSockets --------------------------------------------------------

namespace {
struct FakeInterface {
    const char* name;
};
FakeInterface g_socketsIf{"ISteamNetworkingSockets"}, g_utilsIf{"ISteamNetworkingUtils"};

// Copies the game's options, swapping any per-connection status callback for OnStatus.
std::vector<SteamNetworkingConfigValue_t> WithServerOptions(int n, const SteamNetworkingConfigValue_t* opts) {
    std::vector<SteamNetworkingConfigValue_t> out;
    for (int i = 0; i < n; ++i) {
        if (opts[i].m_eValue == k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged) {
            g_gameCallback = reinterpret_cast<FnSteamNetConnectionStatusChanged>(opts[i].m_val.m_ptr);
            continue;
        }
        out.push_back(opts[i]);
    }
    SteamNetworkingConfigValue_t v{};
    v.SetInt32(k_ESteamNetworkingConfig_IP_AllowWithoutAuth, 2);
    out.push_back(v);
    return out;
}
}  // namespace

DT_EXPORT void* SteamAPI_SteamNetworkingSockets_SteamAPI_v012() { return &g_socketsIf; }

DT_EXPORT HSteamListenSocket SteamAPI_ISteamNetworkingSockets_CreateListenSocketP2P(void*, int vport, int nOptions,
                                                                                   const SteamNetworkingConfigValue_t* opts) {
    if (!g_ok) {
        DT_ERROR("net: the game asked to host, but GNS is not loaded");
        return k_HSteamListenSocket_Invalid;
    }
    const auto& cfg = srv::Cfg();
    auto bind = dt::ParseEndpoint(cfg.bindIp, std::uint16_t(cfg.gamePort));
    SteamNetworkingIPAddr addr{};
    addr.SetIPv4(bind ? bind->ip : 0, std::uint16_t(cfg.gamePort));
    if (!bind || bind->ip == 0) std::memset(addr.m_ipv6, 0, sizeof addr.m_ipv6);  // all interfaces
    auto options = WithServerOptions(nOptions, opts);
    HSteamListenSocket s = g.CreateListenSocketIP(g.sockets, &addr, int(options.size()), options.data());
    if (!s) {
        DT_ERROR("net: cannot listen on UDP %s:%d", cfg.bindIp.c_str(), cfg.gamePort);
        return k_HSteamListenSocket_Invalid;
    }
    g_listen = s;
    DT_INFO("net: hosting. The game's P2P listen (virtual port %d) is UDP %s:%d. Players join with +connect %llu",
            vport, cfg.bindIp.c_str(), cfg.gamePort, srv::ServerSteamId());
    return s;
}

DT_EXPORT HSteamNetConnection SteamAPI_ISteamNetworkingSockets_ConnectP2P(void*, const SteamNetworkingIdentity* who,
                                                                        int vport, int, const SteamNetworkingConfigValue_t*) {
    // RE ledger Q2: whether the host ever dials a joiner is not settled. A server cannot reach a
    // player that is not listening, so fail the attempt the way an unreachable peer would.
    std::lock_guard lk(g_mu);
    Conn c;
    c.h = g_nextFake++;
    c.fake = true;
    c.gameKnows = true;
    c.since = Now();
    if (who) c.lastInfo.m_identityRemote = *who;
    c.lastInfo.m_eState = k_ESteamNetworkingConnectionState_Connecting;
    DT_WARN("net: the game dialed %llu (virtual port %d); a server cannot dial players, failing connection %u",
            who ? who->GetSteamID64() : 0ull, vport, c.h);
    QueueSynthetic(c, k_ESteamNetworkingConnectionState_ProblemDetectedLocally, k_ESteamNetConnectionEnd_Misc_Generic,
                   "dtserver: the server cannot dial players");
    g_conns[c.h] = c;
    return c.h;
}

DT_EXPORT EResult SteamAPI_ISteamNetworkingSockets_AcceptConnection(void*, HSteamNetConnection h) {
    if (!g_ok) return k_EResultFail;
    EResult r = g.AcceptConnection(g.sockets, h);
    if (r != k_EResultOK) DT_WARN("net: accepting connection %u: result %d", h, int(r));
    return r;
}

DT_EXPORT bool SteamAPI_ISteamNetworkingSockets_CloseConnection(void*, HSteamNetConnection h, int reason,
                                                               const char* debug, bool linger) {
    std::lock_guard lk(g_mu);
    auto it = g_conns.find(h);
    bool ours = it != g_conns.end() && (it->second.fake || it->second.closedByUs);
    if (it != g_conns.end()) g_conns.erase(it);
    if (ours) return true;
    if (!g_ok) return false;
    return g.CloseConnection(g.sockets, h, reason, debug, linger);
}

DT_EXPORT bool SteamAPI_ISteamNetworkingSockets_CloseListenSocket(void*, HSteamListenSocket s) {
    if (s == g_listen) {
        g_listen = 0;
        DT_INFO("net: the game stopped hosting");
    }
    return g_ok && g.CloseListenSocket(g.sockets, s);
}

DT_EXPORT void SteamAPI_ISteamNetworkingSockets_SendMessages(void*, int n, SteamNetworkingMessage_t* const* msgs,
                                                            int64* results) {
    if (g_ok) {
        g.SendMessages(g.sockets, n, msgs, results);
        return;
    }
    for (int i = 0; i < n; ++i) {
        if (results) results[i] = -k_EResultNoConnection;
        msgs[i]->Release();
    }
}

DT_EXPORT int SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnConnection(void*, HSteamNetConnection h,
                                                                          SteamNetworkingMessage_t** out, int max) {
    if (!g_ok || max <= 0) return 0;
    std::lock_guard lk(g_mu);
    auto it = g_conns.find(h);
    if (it != g_conns.end() && it->second.fake) return 0;
    int n = g.ReceiveMessagesOnConnection(g.sockets, h, out, max);
    if (n <= 0) return n;
    int kept = 0;
    for (int i = 0; i < n; ++i) {
        SteamNetworkingMessage_t* m = out[i];
        if (dt::sc::IsFrame(m->m_pData, std::size_t(m->m_cbSize))) {
            if (auto f = dt::sc::Decode(m->m_pData, std::size_t(m->m_cbSize)); f && it != g_conns.end())
                HandleFrame(it->second, *f);
            m->Release();
            continue;
        }
        if (it != g_conns.end()) RewriteIdentity(m->m_identityPeer, it->second.gameId);
        out[kept++] = m;
    }
    return kept;
}

DT_EXPORT bool SteamAPI_ISteamNetworkingSockets_GetConnectionInfo(void*, HSteamNetConnection h,
                                                                 SteamNetConnectionInfo_t* info) {
    std::lock_guard lk(g_mu);
    auto it = g_conns.find(h);
    if (it != g_conns.end() && (it->second.fake || it->second.closedByUs)) {
        if (info) *info = it->second.lastInfo;
        return true;
    }
    if (!g_ok || !g.GetConnectionInfo(g.sockets, h, info)) return false;
    if (it != g_conns.end() && info) RewriteIdentity(info->m_identityRemote, it->second.gameId);
    return true;
}

DT_EXPORT EResult SteamAPI_ISteamNetworkingSockets_GetConnectionRealTimeStatus(
    void*, HSteamNetConnection h, SteamNetConnectionRealTimeStatus_t* st, int nLanes,
    SteamNetConnectionRealTimeLaneStatus_t* lanes) {
    if (!g_ok) return k_EResultNoConnection;
    return g.GetConnectionRealTimeStatus(g.sockets, h, st, nLanes, lanes);
}

DT_EXPORT int SteamAPI_ISteamNetworkingSockets_GetDetailedConnectionStatus(void*, HSteamNetConnection h, char* buf,
                                                                          int cb) {
    if (!g_ok) return -1;
    return g.GetDetailedConnectionStatus(g.sockets, h, buf, cb);
}

DT_EXPORT EResult SteamAPI_ISteamNetworkingSockets_ConfigureConnectionLanes(void*, HSteamNetConnection h, int n,
                                                                          const int* prio, const uint16* weights) {
    if (!g_ok) return k_EResultNoConnection;
    return g.ConfigureConnectionLanes(g.sockets, h, n, prio, weights);
}

DT_EXPORT void SteamAPI_ISteamNetworkingSockets_RunCallbacks(void*) {
    if (g_ok) g.RunCallbacks(g.sockets);
    std::deque<SteamNetConnectionStatusChangedCallback_t> pending;
    {
        std::lock_guard lk(g_mu);
        pending.swap(g_synthetic);
    }
    for (auto& cb : pending)
        if (g_gameCallback) g_gameCallback(&cb);
}

// ---- exports: ISteamNetworkingUtils ----------------------------------------------------------

DT_EXPORT void* SteamAPI_SteamNetworkingUtils_SteamAPI_v004() { return &g_utilsIf; }

namespace {
void FreeOwnMessage(SteamNetworkingMessage_t* m) {
    std::free(m->m_pData);
    delete m;
}
}  // namespace

DT_EXPORT SteamNetworkingMessage_t* SteamAPI_ISteamNetworkingUtils_AllocateMessage(void*, int cb) {
    if (g_ok) return g.AllocateMessage(g.utils, cb);
    auto m = new SteamNetworkingMessage_t{};
    m->m_pData = cb > 0 ? std::malloc(std::size_t(cb)) : nullptr;
    m->m_cbSize = cb;
    m->m_pfnRelease = FreeOwnMessage;
    return m;
}

DT_EXPORT void SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess(void*) {}

DT_EXPORT bool SteamAPI_ISteamNetworkingUtils_SetGlobalConfigValueInt32(void*, int key, int32 value) {
    if (key == k_ESteamNetworkingConfig_IP_AllowWithoutAuth) return true;  // the server needs 2
    const auto& cfg = dt::srv::Cfg();
    if (key == k_ESteamNetworkingConfig_SendBufferSize && cfg.sendBufferSize > 0) return true;
    if (key == k_ESteamNetworkingConfig_SendRateMin && cfg.sendRateMin > 0) return true;
    if (key == k_ESteamNetworkingConfig_SendRateMax && cfg.sendRateMax > 0) return true;
    if (key == k_ESteamNetworkingConfig_NagleTime && cfg.nagleTimeUs >= 0) return true;
    if (g_ok && !g.SetGlobalConfigValueInt32(g.utils, key, value))
        DT_INFO("gns: global config %d = %d is Steam-only, ignored", key, value);
    return true;
}

DT_EXPORT bool SteamAPI_ISteamNetworkingUtils_SetGlobalCallback_SteamNetConnectionStatusChanged(
    void*, FnSteamNetConnectionStatusChanged fn) {
    g_gameCallback = fn;
    return true;
}

// ---- exports: identity and message helpers ---------------------------------------------------

DT_EXPORT void SteamAPI_SteamNetworkingIdentity_Clear(SteamNetworkingIdentity* self) { self->Clear(); }
DT_EXPORT void SteamAPI_SteamNetworkingIdentity_SetSteamID64(SteamNetworkingIdentity* self, uint64 id) {
    self->SetSteamID64(id);
}
DT_EXPORT uint64 SteamAPI_SteamNetworkingIdentity_GetSteamID64(SteamNetworkingIdentity* self) {
    return self->GetSteamID64();
}
DT_EXPORT void SteamAPI_SteamNetworkingMessage_t_Release(SteamNetworkingMessage_t* self) { self->Release(); }
