// Interop spike (plan phase 2), run against the real shim and the real Steam client library.
//
//   dt_spike server <dir>          Loads <dir>\steam_api64.dll (the dtserver shim, with GNS beside
//                                  it and DTSERVER_CONFIG set) and drives it the way the game does:
//                                  listen, accept, configure 3 lanes, echo every message back.
//   dt_spike client <steam_api64.dll> <ip:port> [seconds]
//                                  Loads the real Steam library (run it in a folder holding
//                                  steam_appid.txt), dials the server with ConnectByIPAddress as
//                                  dtclient does, sends the side-channel hello and messages on
//                                  3 lanes, and prints what comes back.
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <thread>

#include "../common/sidechannel.h"
#include "../common/steam_types.h"
#include "../common/steamid_codec.h"

using namespace dt::steam;

namespace {

HMODULE g_dll;
void* g_sockets;
void* g_utils;

template <class F>
F Fn(const char* name) {
    auto p = reinterpret_cast<F>(GetProcAddress(g_dll, name));
    if (!p) {
        std::printf("missing export %s\n", name);
        std::exit(3);
    }
    return p;
}

#define FN(type, name) static auto name = Fn<type>("SteamAPI_" #name)
using Accessor = void* (*)();

const char* IdentityText(const SteamNetworkingIdentity& id, char* buf, std::size_t n) {
    if (id.m_eType == k_ESteamNetworkingIdentityType_SteamID) std::snprintf(buf, n, "steamid %llu", id.m_steamID64);
    else if (id.m_eType == k_ESteamNetworkingIdentityType_IPAddress)
        std::snprintf(buf, n, "ip %s", dt::FormatEndpoint({id.m_ip.GetIPv4(), id.m_ip.m_port}).c_str());
    else std::snprintf(buf, n, "type %d", int(id.m_eType));
    return buf;
}

void ConfigureLanes(HSteamNetConnection h) {
    auto cfg = reinterpret_cast<EResult (*)(void*, HSteamNetConnection, int, const int*, const uint16*)>(
        GetProcAddress(g_dll, "SteamAPI_ISteamNetworkingSockets_ConfigureConnectionLanes"));
    int prio[3] = {0, 1, 0};
    uint16 weight[3] = {1, 1, 4};
    EResult r = cfg ? cfg(g_sockets, h, 3, prio, weight) : k_EResultFail;
    std::printf("  lanes: ConfigureConnectionLanes(3) = %d\n", int(r));
}

void Send(HSteamNetConnection h, const void* data, int size, int lane, int flags) {
    FN(SteamNetworkingMessage_t* (*)(void*, int), ISteamNetworkingUtils_AllocateMessage);
    FN(void (*)(void*, int, SteamNetworkingMessage_t* const*, int64*), ISteamNetworkingSockets_SendMessages);
    SteamNetworkingMessage_t* m = ISteamNetworkingUtils_AllocateMessage(g_utils, size);
    std::memcpy(m->m_pData, data, std::size_t(size));
    m->m_conn = h;
    m->m_nFlags = flags;
    m->m_idxLane = uint16(lane);
    int64 result = 0;
    ISteamNetworkingSockets_SendMessages(g_sockets, 1, &m, &result);
    if (result < 0) std::printf("  send on lane %d failed: %lld\n", lane, result);
}

// ---------------- server ----------------

std::set<HSteamNetConnection> g_serverConns;

void ServerStatus(SteamNetConnectionStatusChangedCallback_t* cb) {
    FN(EResult (*)(void*, HSteamNetConnection), ISteamNetworkingSockets_AcceptConnection);
    FN(bool (*)(void*, HSteamNetConnection, int, const char*, bool), ISteamNetworkingSockets_CloseConnection);
    char id[96];
    std::printf("[server] conn %u state %d -> %d, remote %s, end %d '%s'\n", cb->m_hConn, cb->m_eOldState,
                cb->m_info.m_eState, IdentityText(cb->m_info.m_identityRemote, id, sizeof id), cb->m_info.m_eEndReason,
                cb->m_info.m_szEndDebug);
    switch (cb->m_info.m_eState) {
        case k_ESteamNetworkingConnectionState_Connecting:
            std::printf("  accept = %d\n", int(ISteamNetworkingSockets_AcceptConnection(g_sockets, cb->m_hConn)));
            break;
        case k_ESteamNetworkingConnectionState_Connected:
            g_serverConns.insert(cb->m_hConn);
            ConfigureLanes(cb->m_hConn);
            break;
        case k_ESteamNetworkingConnectionState_ClosedByPeer:
        case k_ESteamNetworkingConnectionState_ProblemDetectedLocally:
            g_serverConns.erase(cb->m_hConn);
            ISteamNetworkingSockets_CloseConnection(g_sockets, cb->m_hConn, 0, nullptr, false);
            break;
    }
}

int Server(const char* dir) {
    std::string path = std::string(dir) + "\\steam_api64.dll";
    g_dll = LoadLibraryExA(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_dll) return std::printf("cannot load %s (%lu)\n", path.c_str(), GetLastError()), 2;
    if (!GetProcAddress(g_dll, "DtServerShimVersion")) return std::printf("%s is not the dtserver shim\n", path.c_str()), 2;
    char err[1024] = {};
    if (Fn<int (*)(const char*, char*)>("SteamInternal_SteamAPI_Init")(nullptr, err) != 0)
        return std::printf("init failed: %s\n", err), 2;
    Fn<void (*)()>("SteamAPI_ManualDispatch_Init")();
    g_sockets = Fn<Accessor>("SteamAPI_SteamNetworkingSockets_SteamAPI_v012")();
    g_utils = Fn<Accessor>("SteamAPI_SteamNetworkingUtils_SteamAPI_v004")();
    FN(bool (*)(void*, FnSteamNetConnectionStatusChanged), ISteamNetworkingUtils_SetGlobalCallback_SteamNetConnectionStatusChanged);
    FN(HSteamListenSocket (*)(void*, int, int, const SteamNetworkingConfigValue_t*), ISteamNetworkingSockets_CreateListenSocketP2P);
    FN(void (*)(void*), ISteamNetworkingSockets_RunCallbacks);
    FN(int (*)(void*, HSteamNetConnection, SteamNetworkingMessage_t**, int), ISteamNetworkingSockets_ReceiveMessagesOnConnection);
    FN(void (*)(int), ManualDispatch_RunFrame);
    ISteamNetworkingUtils_SetGlobalCallback_SteamNetConnectionStatusChanged(g_utils, ServerStatus);
    HSteamListenSocket ls = ISteamNetworkingSockets_CreateListenSocketP2P(g_sockets, 0, 0, nullptr);
    std::printf("[server] listen socket %u; serving until the console's stop (or Ctrl+C)\n", ls);
    if (!ls) return 2;
    for (;;) {
        ManualDispatch_RunFrame(1);  // the shim's tick: console, kicks, stop
        ISteamNetworkingSockets_RunCallbacks(g_sockets);
        for (HSteamNetConnection h : std::set(g_serverConns)) {
            SteamNetworkingMessage_t* msgs[16];
            int n = ISteamNetworkingSockets_ReceiveMessagesOnConnection(g_sockets, h, msgs, 16);
            for (int i = 0; i < n; ++i) {
                char id[96];
                std::string text(static_cast<char*>(msgs[i]->m_pData), std::size_t(msgs[i]->m_cbSize));
                std::printf("[server] conn %u lane %u from %s: %s\n", h, msgs[i]->m_idxLane,
                            IdentityText(msgs[i]->m_identityPeer, id, sizeof id), text.c_str());
                std::string reply = "echo:" + text;
                Send(h, reply.data(), int(reply.size()), msgs[i]->m_idxLane, k_nSteamNetworkingSend_Reliable);
                msgs[i]->Release();
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}

// ---------------- client ----------------

HSteamNetConnection g_conn = 0;
int g_clientState = 0;

void ClientStatus(SteamNetConnectionStatusChangedCallback_t* cb) {
    char id[96];
    std::printf("[client] conn %u state %d -> %d, remote %s, end %d '%s'\n", cb->m_hConn, cb->m_eOldState,
                cb->m_info.m_eState, IdentityText(cb->m_info.m_identityRemote, id, sizeof id), cb->m_info.m_eEndReason,
                cb->m_info.m_szEndDebug);
    g_clientState = cb->m_info.m_eState;
}

int Client(const char* dllPath, const char* address, int seconds) {
    auto ep = dt::ParseEndpoint(address, 27015);
    if (!ep) return std::printf("bad address %s\n", address), 2;
    g_dll = LoadLibraryA(dllPath);
    if (!g_dll) return std::printf("cannot load %s (%lu)\n", dllPath, GetLastError()), 2;
    char err[1024] = {};
    int init = Fn<int (*)(char*)>("SteamAPI_InitFlat")(err);
    if (init != 0) return std::printf("SteamAPI_InitFlat = %d: %s\n", init, err), 2;
    g_sockets = Fn<Accessor>("SteamAPI_SteamNetworkingSockets_SteamAPI_v012")();
    g_utils = Fn<Accessor>("SteamAPI_SteamNetworkingUtils_SteamAPI_v004")();
    void* user = Fn<Accessor>("SteamAPI_SteamUser_v023")();
    void* friends = Fn<Accessor>("SteamAPI_SteamFriends_v017")();
    FN(uint64 (*)(void*), ISteamUser_GetSteamID);
    FN(const char* (*)(void*), ISteamFriends_GetPersonaName);
    FN(bool (*)(void*, FnSteamNetConnectionStatusChanged), ISteamNetworkingUtils_SetGlobalCallback_SteamNetConnectionStatusChanged);
    FN(HSteamNetConnection (*)(void*, const SteamNetworkingIPAddr*, int, const SteamNetworkingConfigValue_t*), ISteamNetworkingSockets_ConnectByIPAddress);
    FN(void (*)(void*), ISteamNetworkingSockets_RunCallbacks);
    FN(int (*)(void*, HSteamNetConnection, SteamNetworkingMessage_t**, int), ISteamNetworkingSockets_ReceiveMessagesOnConnection);
    FN(bool (*)(void*, HSteamNetConnection, SteamNetConnectionInfo_t*), ISteamNetworkingSockets_GetConnectionInfo);
    FN(EResult (*)(void*, HSteamNetConnection, SteamNetConnectionRealTimeStatus_t*, int, SteamNetConnectionRealTimeLaneStatus_t*), ISteamNetworkingSockets_GetConnectionRealTimeStatus);
    FN(bool (*)(void*, HSteamNetConnection, int, const char*, bool), ISteamNetworkingSockets_CloseConnection);
    FN(void (*)(), RunCallbacks);
    FN(void (*)(), Shutdown);
    std::printf("[client] Steam up as %llu ('%s')\n", ISteamUser_GetSteamID(user), ISteamFriends_GetPersonaName(friends));

    ISteamNetworkingUtils_SetGlobalCallback_SteamNetConnectionStatusChanged(g_utils, ClientStatus);
    SteamNetworkingIPAddr addr{};
    addr.SetIPv4(ep->ip, ep->port);
    SteamNetworkingConfigValue_t opt{};
    opt.SetInt32(k_ESteamNetworkingConfig_IP_AllowWithoutAuth, 2);
    g_conn = ISteamNetworkingSockets_ConnectByIPAddress(g_sockets, &addr, 1, &opt);
    std::printf("[client] ConnectByIPAddress(%s) = %u\n", address, g_conn);

    bool sent = false;
    int echoes = 0;
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end && g_clientState != 4 && g_clientState != 5) {
        RunCallbacks();
        ISteamNetworkingSockets_RunCallbacks(g_sockets);
        if (g_clientState == k_ESteamNetworkingConnectionState_Connected && !sent) {
            sent = true;
            SteamNetConnectionInfo_t info{};
            ISteamNetworkingSockets_GetConnectionInfo(g_sockets, g_conn, &info);
            char id[96];
            std::printf("[client] connected; server identity %s, description '%s'\n",
                        IdentityText(info.m_identityRemote, id, sizeof id), info.m_szConnectionDescription);
            ConfigureLanes(g_conn);
            auto hello = dt::sc::Encode({dt::sc::Type::Hello, {ISteamFriends_GetPersonaName(friends), "spike"}});
            Send(g_conn, hello.data(), int(hello.size()), 0, k_nSteamNetworkingSend_Reliable);
            for (int lane = 0; lane < 3; ++lane) {
                std::string text = "lane " + std::to_string(lane) + " hello";
                Send(g_conn, text.data(), int(text.size()), lane, k_nSteamNetworkingSend_Reliable);
            }
            std::string big(60000, 'x');  // fragmentation across packets
            Send(g_conn, big.data(), int(big.size()), 2, k_nSteamNetworkingSend_Reliable);
        }
        if (g_conn) {
            SteamNetworkingMessage_t* msgs[16];
            int n = ISteamNetworkingSockets_ReceiveMessagesOnConnection(g_sockets, g_conn, msgs, 16);
            for (int i = 0; i < n; ++i) {
                if (auto f = dt::sc::Decode(msgs[i]->m_pData, std::size_t(msgs[i]->m_cbSize))) {
                    std::printf("[client] side channel type %d:", int(f->type));
                    for (auto& s : f->fields) std::printf(" '%s'", s.c_str());
                    std::printf("\n");
                } else {
                    std::string text(static_cast<char*>(msgs[i]->m_pData), std::size_t(msgs[i]->m_cbSize));
                    std::printf("[client] lane %u: %s (%d bytes)\n", msgs[i]->m_idxLane,
                                text.size() > 40 ? (text.substr(0, 12) + "...").c_str() : text.c_str(), msgs[i]->m_cbSize);
                    ++echoes;
                }
                msgs[i]->Release();
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    if (g_conn && g_clientState == k_ESteamNetworkingConnectionState_Connected) {
        SteamNetConnectionRealTimeStatus_t st{};
        SteamNetConnectionRealTimeLaneStatus_t lanes[3]{};
        EResult r = ISteamNetworkingSockets_GetConnectionRealTimeStatus(g_sockets, g_conn, &st, 3, lanes);
        std::printf("[client] realtime status = %d: ping %d ms, quality %.2f/%.2f, out %.0f B/s, in %.0f B/s, "
                    "send rate %d B/s, pending %d/%d\n", int(r), st.m_nPing, st.m_flConnectionQualityLocal,
                    st.m_flConnectionQualityRemote, st.m_flOutBytesPerSec, st.m_flInBytesPerSec, st.m_nSendRateBytesPerSecond,
                    st.m_cbPendingReliable, st.m_cbSentUnackedReliable);
        ISteamNetworkingSockets_CloseConnection(g_sockets, g_conn, 0, "spike done", true);
    }
    std::printf("[client] %d echo(es) received, final state %d\n", echoes, g_clientState);
    for (int i = 0; i < 20; ++i) {  // let the close go out
        ISteamNetworkingSockets_RunCallbacks(g_sockets);
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    Shutdown();
    return echoes >= 4 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc >= 3 && std::strcmp(argv[1], "server") == 0) return Server(argv[2]);
    if (argc >= 4 && std::strcmp(argv[1], "client") == 0) return Client(argv[2], argv[3], argc > 4 ? std::atoi(argv[4]) : 20);
    std::printf("usage: dt_spike server <shim dir> | dt_spike client <steam_api64.dll> <ip:port> [seconds]\n");
    return 2;
}
