// dtclient: lets an unmodified Dirt Town join a dtserver by address.
//
// Loaded as version.dll from the game folder. At load it rewrites a few of dirttown.exe's import
// table entries for steam_api64.dll (the game uses Steam's flat API):
//
// - ConnectP2P to a dtserver ID (see common/steamid_codec.h) becomes ConnectByIPAddress to the
//   address inside the ID, on the same Steam networking interface. Every other dial, such as
//   the links between players, goes to Steam unchanged.
// - For those server connections, GetConnectionInfo, received messages and status callbacks
//   report the server's SteamID instead of a bare address, so the game sees the host it dialed.
// - ReceiveMessagesOnConnection strips the server's side-channel frames (MOTD, say, kick
//   reasons) and shows them as toasts.
// - SteamAPI_ManualDispatch_GetNextCallback hands the game a Steam "join game" request
//   (GameRichPresenceJoinRequested_t, "+connect <server id>") when the player picks JOIN in the
//   in-game server browser (browser.cpp). The main menu takes it as it takes a friend's invite.
//
// One piece of game code is patched, and it does nothing until a dtserver says so: a sale's crew
// (common/crew.h). The server's seat is a player to the game, so a lone player sold as a crew of
// two. While connected to a server whose welcome says it is not crew, the sell function counts
// one less, so the truck card and the sale sent to the server show the players alone.
#include <windows.h>

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../common/aob.h"
#include "../common/asphalt_patch.h"
#include "../common/crew.h"
#include "../common/log.h"
#include "../common/sidechannel.h"
#include "../common/steam_types.h"
#include "../common/steamid_codec.h"
#include "../common/toml_lite.h"
#include "../common/version.h"
#include "browser.h"
#include "chat.h"
#include "switcher.h"
#include "toast.h"

using namespace dt::steam;

namespace {

constexpr const char* kModVersion = dt::kVersion;  // a server lets in only its own version

// ---- originals, taken from the import table ----
using ConnectP2P_t = HSteamNetConnection (*)(void*, const SteamNetworkingIdentity*, int, int,
                                             const SteamNetworkingConfigValue_t*);
using ConnectByIP_t = HSteamNetConnection (*)(void*, const SteamNetworkingIPAddr*, int,
                                              const SteamNetworkingConfigValue_t*);
using GetConnectionInfo_t = bool (*)(void*, HSteamNetConnection, SteamNetConnectionInfo_t*);
using Receive_t = int (*)(void*, HSteamNetConnection, SteamNetworkingMessage_t**, int);
using Close_t = bool (*)(void*, HSteamNetConnection, int, const char*, bool);
using SetGlobalCb_t = bool (*)(void*, FnSteamNetConnectionStatusChanged);
using SendToConn_t = EResult (*)(void*, HSteamNetConnection, const void*, uint32, int, int64*);
using PersonaName_t = const char* (*)(void*);
using Friends_t = void* (*)();
using GetNextCallback_t = bool (*)(HSteamPipe, CallbackMsg_t*);
using FreeLastCallback_t = void (*)(HSteamPipe);

ConnectP2P_t o_ConnectP2P;
ConnectByIP_t o_ConnectByIP;
GetConnectionInfo_t o_GetConnectionInfo;
Receive_t o_Receive;
Close_t o_Close;
SetGlobalCb_t o_SetGlobalCb;
SendToConn_t o_SendToConn;
PersonaName_t o_PersonaName;
Friends_t o_Friends;
GetNextCallback_t o_GetNextCallback;
FreeLastCallback_t o_FreeLastCallback;

// GameRichPresenceJoinRequested_t: what Steam sends when the player accepts a friend's invite.
// The game reads m_rgchConnect and strips a leading "+connect " (RE ledger Q8).
constexpr int kJoinRequestedCallback = 337;
#pragma pack(push, 8)
struct JoinRequested {
    uint64 m_steamIDFriend;
    char m_rgchConnect[256];
};
#pragma pack(pop)
static_assert(sizeof(JoinRequested) == 264);
JoinRequested g_joinMsg;
bool g_joinOutstanding = false;  // the game holds our callback and has not freed it yet

struct ServerConn {
    uint64 serverId = 0;
    void* sockets = nullptr;  // the interface the game dialed on
    bool helloSent = false;
    std::string serverName;
    std::string chatPrefix = "Server";
    std::string kickReason;
};

std::recursive_mutex g_mu;
std::map<HSteamNetConnection, ServerConn> g_servers;
FnSteamNetConnectionStatusChanged g_gameGlobalCb = nullptr;
FnSteamNetConnectionStatusChanged g_gameConnCb = nullptr;  // from a ConnectP2P option, if any
std::atomic<bool> g_toastsWanted{true};
std::atomic<bool> g_toastsStarted{false};
std::atomic<bool> g_chatEnabled{true};

// ---- a sale's crew ----

volatile std::uint8_t* g_crewFlag = nullptr;  // in the stub's page: 1 = the server is not crew

void SetServerNotCrew(bool on) {
    if (g_crewFlag && *g_crewFlag != (on ? 1 : 0)) {
        *g_crewFlag = on ? 1 : 0;
        DT_INFO("crew: the server's seat is %s", on ? "left out of a sale's crew" : "counted, as the game does");
    }
}

// The sell function's `cmovne edx,eax; mov [r12+crew],edx` becomes a jmp to:
//   cmovne edx,eax; cmp byte [rip+flag],0; je store; cmp edx,1; jle store; dec edx
//   store: mov [r12+crew],edx; jmp back
void InstallCrewPatch() {
    std::string why;
    auto sell = dt::crew::FindSellSite(&why);
    if (!sell) {
        DT_WARN("crew: %s; a sale on a dtserver counts the server's seat", why.c_str());
        return;
    }
    std::uint8_t* site = sell->cmov;
    std::uint8_t* mem = dt::aob::AllocNear(site);
    if (!mem) {
        DT_WARN("crew: no free page near the game's code; a sale on a dtserver counts the server's seat");
        return;
    }
    auto rel = [](const std::uint8_t* from, const void* to) {
        return std::int32_t(reinterpret_cast<std::intptr_t>(to) - reinterpret_cast<std::intptr_t>(from));
    };
    std::uint8_t* flag = mem + 0x80;
    std::uint8_t code[] = {
        0x0F, 0x45, 0xD0,                    // cmovne edx,eax
        0x80, 0x3D, 0, 0, 0, 0, 0x00,        // cmp byte [rip+flag],0
        0x74, 0x07,                          // je store
        0x83, 0xFA, 0x01, 0x7E, 0x02,        // cmp edx,1; jle store
        0xFF, 0xCA,                          // dec edx
        0x41, 0x89, 0x54, 0x24, sell->saleCrew,  // store: mov [r12+crew],edx
        0xE9, 0, 0, 0, 0,                    // jmp back
    };
    std::int32_t r = rel(mem + 10, flag);
    std::memcpy(code + 5, &r, 4);
    r = rel(mem + sizeof code, site + 8);
    std::memcpy(code + sizeof code - 4, &r, 4);
    std::memcpy(mem, code, sizeof code);
    *flag = 0;
    FlushInstructionCache(GetCurrentProcess(), mem, sizeof code);

    std::uint8_t jmp[8] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    r = rel(site + 5, mem);
    std::memcpy(jmp + 1, &r, 4);
    if (!dt::aob::WriteCode(site, jmp, sizeof jmp)) {
        DT_WARN("crew: VirtualProtect failed; a sale on a dtserver counts the server's seat");
        return;
    }
    g_crewFlag = flag;
    DT_INFO("crew: the sell function is ready to leave out a dtserver's seat");
}

std::string ModuleDir() {
    char buf[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string s(buf, n);
    auto slash = s.find_last_of("\\/");
    return slash == std::string::npos ? std::string() : s.substr(0, slash + 1);
}

void EnsureToasts() {
    if (g_toastsWanted && !g_toastsStarted.exchange(true)) dt::client::ToastStart();
}

void SendHello(HSteamNetConnection h, ServerConn& s) {
    if (s.helloSent || !o_SendToConn) return;
    std::string name;
    if (o_Friends && o_PersonaName)
        if (void* f = o_Friends()) name = o_PersonaName(f);
    auto bytes = dt::sc::Encode({dt::sc::Type::Hello, {name, kModVersion}});
    o_SendToConn(s.sockets, h, bytes.data(), uint32(bytes.size()), k_nSteamNetworkingSend_Reliable, nullptr);
    s.helloSent = true;
    DT_INFO("sent hello to the server on connection %u", h);
}

void SendChatMessage(const std::string& text) {
    if (text.empty() || !o_SendToConn) return;
    std::lock_guard lk(g_mu);
    auto bytes = dt::sc::Encode({dt::sc::Type::Chat, {text}});
    for (auto& [h, s] : g_servers) {
        if (s.helloSent && s.sockets) {
            o_SendToConn(s.sockets, h, bytes.data(), uint32(bytes.size()), k_nSteamNetworkingSend_Reliable, nullptr);
            break;
        }
    }
}

void HandleFrame(ServerConn& s, const dt::sc::Frame& f) {
    using dt::sc::Type;
    auto field = [&](std::size_t i) { return i < f.fields.size() ? f.fields[i] : std::string(); };
    switch (f.type) {
        case Type::Welcome:
            s.serverName = field(0);
            s.chatPrefix = field(3).empty() ? std::string("Server") : field(3);
            SetServerNotCrew(field(2) == "1");
            DT_INFO("welcome from '%s': %s", field(0).c_str(), field(1).c_str());
            dt::client::Toast("Connected to " + field(0));
            if (!field(1).empty()) dt::client::Toast(field(1), 12);
            dt::client::ChatSetConnected(true);
            break;
        case Type::Say: {
            std::string srv = s.serverName.empty() ? std::string("Server") : s.serverName;
            std::string tag = s.chatPrefix.empty() ? std::string("Server") : s.chatPrefix;
            DT_INFO("server says: %s", field(0).c_str());
            if (g_chatEnabled) {
                dt::client::ChatPush(tag, field(0), true);
            } else {
                dt::client::Toast(srv + ": " + field(0), 10);
            }
            break;
        }
        case Type::Chat:
            DT_INFO("chat <%s>: %s", field(0).c_str(), field(1).c_str());
            dt::client::ChatPush(field(0), field(1), false);
            break;
        case Type::Kick:
            s.kickReason = field(0);
            DT_INFO("kicked: %s", field(0).c_str());
            dt::client::Toast("Removed from the server: " + field(0), 15);
            break;
        case Type::Shutdown: {
            std::string tag = s.chatPrefix.empty() ? std::string("Server") : s.chatPrefix;
            DT_INFO("server stopping in %s s: %s", field(0).c_str(), field(1).c_str());
            dt::client::Toast(field(1) + " (in " + field(0) + " s)", 12);
            dt::client::ChatPush(tag, field(1) + " (in " + field(0) + " s)", true);
            break;
        }
        default:
            DT_WARN("unknown side-channel frame %d", int(f.type));
    }
}

void RewriteToServer(SteamNetworkingIdentity& ident, uint64 serverId) {
    if (ident.GetSteamID64() != serverId) ident.SetSteamID64(serverId);
}

// Wraps the game's status callback: server connections get the server's identity and a hello
// once connected.
void OnStatus(SteamNetConnectionStatusChangedCallback_t* cb) {
    bool isServer = false;
    {
        std::lock_guard lk(g_mu);
        auto it = g_servers.find(cb->m_hConn);
        if (it != g_servers.end()) {
            isServer = true;
            RewriteToServer(cb->m_info.m_identityRemote, it->second.serverId);
            int st = cb->m_info.m_eState;
            if (st == k_ESteamNetworkingConnectionState_Connected) {
                DT_INFO("connected to the server (connection %u)", cb->m_hConn);
                SendHello(cb->m_hConn, it->second);
            } else if (st == k_ESteamNetworkingConnectionState_ClosedByPeer ||
                       st == k_ESteamNetworkingConnectionState_ProblemDetectedLocally) {
                DT_INFO("server connection %u ended: %d %s", cb->m_hConn, cb->m_info.m_eEndReason,
                        cb->m_info.m_szEndDebug);
                if (it->second.kickReason.empty() && st == k_ESteamNetworkingConnectionState_ProblemDetectedLocally)
                    dt::client::Toast(std::string("Lost the server: ") + cb->m_info.m_szEndDebug, 12);
            }
        }
    }
    // A per-connection callback only ever arrives here for the server connections we dialed.
    auto target = isServer && g_gameConnCb ? g_gameConnCb : g_gameGlobalCb;
    if (target) target(cb);
}

// ---- hooks ----

HSteamNetConnection H_ConnectP2P(void* self, const SteamNetworkingIdentity* who, int vport, int nOpt,
                                 const SteamNetworkingConfigValue_t* opts) {
    uint64 id = who ? who->GetSteamID64() : 0;
    auto ep = dt::DecodeId(id, dt::IdKind::Server);
    if (!ep || !o_ConnectByIP) return o_ConnectP2P(self, who, vport, nOpt, opts);

    std::vector<SteamNetworkingConfigValue_t> options;
    for (int i = 0; i < nOpt; ++i) {
        if (opts[i].m_eValue == k_ESteamNetworkingConfig_IP_AllowWithoutAuth) continue;
        if (opts[i].m_eValue == k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged) {
            g_gameConnCb = reinterpret_cast<FnSteamNetConnectionStatusChanged>(opts[i].m_val.m_ptr);
            SteamNetworkingConfigValue_t v = opts[i];
            v.m_val.m_ptr = reinterpret_cast<void*>(&OnStatus);
            options.push_back(v);
            continue;
        }
        options.push_back(opts[i]);
    }
    SteamNetworkingConfigValue_t allow{};
    allow.SetInt32(k_ESteamNetworkingConfig_IP_AllowWithoutAuth, 2);
    options.push_back(allow);

    SteamNetworkingIPAddr addr{};
    addr.SetIPv4(ep->ip, ep->port);
    std::lock_guard lk(g_mu);
    HSteamNetConnection h = o_ConnectByIP(self, &addr, int(options.size()), options.data());
    DT_INFO("dialing dtserver %llu at %s (virtual port %d): connection %u", id, dt::FormatEndpoint(*ep).c_str(), vport, h);
    if (h) {
        ServerConn s;
        s.serverId = id;
        s.sockets = self;
        g_servers[h] = s;
        EnsureToasts();
        dt::client::BrowserSetConnectedCount(int(g_servers.size()));
    }
    dt::client::BrowserNoteDial(id);
    return h;
}

bool H_GetConnectionInfo(void* self, HSteamNetConnection h, SteamNetConnectionInfo_t* info) {
    bool ok = o_GetConnectionInfo(self, h, info);
    if (ok && info) {
        std::lock_guard lk(g_mu);
        auto it = g_servers.find(h);
        if (it != g_servers.end()) RewriteToServer(info->m_identityRemote, it->second.serverId);
    }
    return ok;
}

int H_Receive(void* self, HSteamNetConnection h, SteamNetworkingMessage_t** out, int max) {
    int n = o_Receive(self, h, out, max);
    if (n <= 0) return n;
    std::lock_guard lk(g_mu);
    auto it = g_servers.find(h);
    if (it == g_servers.end()) return n;
    int kept = 0;
    for (int i = 0; i < n; ++i) {
        SteamNetworkingMessage_t* m = out[i];
        if (dt::sc::IsFrame(m->m_pData, std::size_t(m->m_cbSize))) {
            if (auto f = dt::sc::Decode(m->m_pData, std::size_t(m->m_cbSize))) HandleFrame(it->second, *f);
            m->Release();
            continue;
        }
        RewriteToServer(m->m_identityPeer, it->second.serverId);
        out[kept++] = m;
    }
    return kept;
}

bool H_Close(void* self, HSteamNetConnection h, int reason, const char* debug, bool linger) {
    {
        std::lock_guard lk(g_mu);
        g_servers.erase(h);
        dt::client::BrowserSetConnectedCount(int(g_servers.size()));
        if (g_servers.empty()) {
            SetServerNotCrew(false);
            dt::client::ChatSetConnected(false);
        }
    }
    return o_Close(self, h, reason, debug, linger);
}

bool H_SetGlobalCb(void* self, FnSteamNetConnectionStatusChanged fn) {
    g_gameGlobalCb = fn;
    return o_SetGlobalCb(self, fn ? &OnStatus : nullptr);
}

bool H_GetNextCallback(HSteamPipe pipe, CallbackMsg_t* msg) {
    if (!g_joinOutstanding && msg) {
        if (auto id = dt::client::TakeJoinRequest()) {
            std::memset(&g_joinMsg, 0, sizeof g_joinMsg);
            std::snprintf(g_joinMsg.m_rgchConnect, sizeof g_joinMsg.m_rgchConnect, "+connect %llu", *id);
            msg->m_hSteamUser = 0;
            msg->m_iCallback = kJoinRequestedCallback;
            msg->m_pubParam = reinterpret_cast<uint8*>(&g_joinMsg);
            msg->m_cubParam = int(sizeof g_joinMsg);
            g_joinOutstanding = true;
            DT_INFO("handing the game a join request: %s", g_joinMsg.m_rgchConnect);
            return true;
        }
    }
    return o_GetNextCallback(pipe, msg);
}

void H_FreeLastCallback(HSteamPipe pipe) {
    if (g_joinOutstanding) {  // ours, not Steam's
        g_joinOutstanding = false;
        return;
    }
    o_FreeLastCallback(pipe);
}

// ---- import table patching ----

struct Hook {
    const char* name;
    void* replacement;
    void** original;
};

int PatchImports(HMODULE exe, const char* dllName, Hook* hooks, int count) {
    auto base = reinterpret_cast<std::uint8_t*>(exe);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    int patched = 0;
    for (auto d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d) {
        if (_stricmp(reinterpret_cast<char*>(base + d->Name), dllName) != 0) continue;
        auto names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        auto slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            for (int i = 0; i < count; ++i) {
                if (std::strcmp(reinterpret_cast<char*>(ibn->Name), hooks[i].name) != 0) continue;
                DWORD old;
                VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
                *hooks[i].original = reinterpret_cast<void*>(slots->u1.Function);
                slots->u1.Function = reinterpret_cast<ULONG_PTR>(hooks[i].replacement);
                VirtualProtect(&slots->u1.Function, sizeof(void*), old, &old);
                ++patched;
            }
        }
    }
    return patched;
}

// "F1".."F12", "Insert", "Home", "End", "PageUp", "PageDown", "Pause", "ScrollLock" -> virtual key.
unsigned KeyCode(const std::string& name) {
    std::string n;
    for (char c : name) n += char(std::tolower(static_cast<unsigned char>(c)));
    if (n.size() == 1 && n[0] >= 'a' && n[0] <= 'z') return unsigned(std::toupper(static_cast<unsigned char>(n[0])));
    if (n.size() >= 2 && n[0] == 'f') {
        int f = std::atoi(n.c_str() + 1);
        if (f >= 1 && f <= 12) return unsigned(VK_F1 + f - 1);
    }
    static const std::map<std::string, unsigned> named = {
        {"enter", VK_RETURN},      {"return", VK_RETURN},
        {"tab", VK_TAB},           {"insert", VK_INSERT},     {"home", VK_HOME},       {"end", VK_END},
        {"pageup", VK_PRIOR},      {"pagedown", VK_NEXT},     {"pause", VK_PAUSE},     {"scrolllock", VK_SCROLL},
        {"numpad+", VK_ADD},       {"num+", VK_ADD},          {"add", VK_ADD},
        {"numpad-", VK_SUBTRACT},  {"num-", VK_SUBTRACT},     {"subtract", VK_SUBTRACT},
        {"numpad*", VK_MULTIPLY},  {"num*", VK_MULTIPLY},     {"numpad/", VK_DIVIDE},  {"num/", VK_DIVIDE}};
    auto it = named.find(n);
    return it == named.end() ? 0 : it->second;
}

void Init() {
    std::string dir = ModuleDir();
    dt::log::Open(dir + "dtclient.log", 2 * 1024 * 1024, false);
    DT_INFO("dtclient %s loaded", kModVersion);

    dt::client::BrowserConfig browser;
    dt::client::ChatConfig chat;
    dt::client::SwitcherConfig switcher;
    bool asphaltEnabled = false;
    std::string err;
    if (auto doc = dt::toml::ParseFile(dir + "dtclient.toml", &err)) {
        g_toastsWanted = doc->Get("ui").GetBool("toasts", true);
        asphaltEnabled = doc->Get("asphalt").GetBool("enabled", false);
        const auto& b = doc->Get("browser");
        browser.enabled = b.GetBool("enabled", true);
        std::string key = b.GetString("key", "F7");
        if (unsigned vk = KeyCode(key)) {
            browser.key = vk;
            browser.keyName = key;
        } else {
            DT_WARN("[browser] key = \"%s\" is not a key the browser knows; using F7", key.c_str());
        }
        browser.scale = b.GetFloat("scale", 1.0);
        if (!(browser.scale >= 0.5 && browser.scale <= 3.0)) browser.scale = 1.0;
        browser.listPath = b.GetString("servers", "");

        const auto& ch = doc->Get("chat");
        chat.enabled = ch.GetBool("enabled", true);
        std::string chKey = ch.GetString("key", "T");
        if (unsigned vk = KeyCode(chKey)) {
            chat.key = vk;
            chat.keyName = chKey;
        } else {
            DT_WARN("[chat] key = \"%s\" is not a key the chat knows; using T", chKey.c_str());
        }

        const auto& sw = doc->Get("switcher");
        switcher.enabled = sw.GetBool("enabled", true);
        std::string swKey = sw.GetString("key", "Numpad+");
        if (unsigned vk = KeyCode(swKey)) {
            switcher.key = vk;
            switcher.keyName = swKey;
        } else {
            DT_WARN("[switcher] key = \"%s\" is not a key the switcher knows; using Numpad+", swKey.c_str());
        }
        std::string swPrev = sw.GetString("prev_key", "Numpad-");
        if (swPrev.empty()) {
            switcher.prevKey = 0;
            switcher.prevKeyName.clear();
        } else if (unsigned vk = KeyCode(swPrev)) {
            switcher.prevKey = vk;
            switcher.prevKeyName = swPrev;
        } else {
            DT_WARN("[switcher] prev_key = \"%s\" is not a key the switcher knows; using Numpad-", swPrev.c_str());
        }
    }
    browser.toasts = g_toastsWanted;
    browser.gameDir = dir;
    switcher.toasts = g_toastsWanted;

    HMODULE steam = GetModuleHandleA("steam_api64.dll");
    if (!steam) {
        DT_WARN("steam_api64.dll is not loaded; nothing to do");
        return;
    }
    if (GetProcAddress(steam, "DtServerShimVersion")) {
        DT_INFO("this is a dtserver install (the shim is steam_api64.dll); the client mod stays off");
        return;
    }
    o_ConnectByIP = reinterpret_cast<ConnectByIP_t>(GetProcAddress(steam, "SteamAPI_ISteamNetworkingSockets_ConnectByIPAddress"));
    o_SendToConn = reinterpret_cast<SendToConn_t>(GetProcAddress(steam, "SteamAPI_ISteamNetworkingSockets_SendMessageToConnection"));
    o_PersonaName = reinterpret_cast<PersonaName_t>(GetProcAddress(steam, "SteamAPI_ISteamFriends_GetPersonaName"));
    o_Friends = reinterpret_cast<Friends_t>(GetProcAddress(steam, "SteamAPI_SteamFriends_v017"));
    if (!o_ConnectByIP || !o_SendToConn) {
        DT_ERROR("steam_api64.dll lacks ConnectByIPAddress or SendMessageToConnection; the mod is off");
        return;
    }
    Hook hooks[] = {
        {"SteamAPI_ISteamNetworkingSockets_ConnectP2P", reinterpret_cast<void*>(&H_ConnectP2P), reinterpret_cast<void**>(&o_ConnectP2P)},
        {"SteamAPI_ISteamNetworkingSockets_GetConnectionInfo", reinterpret_cast<void*>(&H_GetConnectionInfo), reinterpret_cast<void**>(&o_GetConnectionInfo)},
        {"SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnConnection", reinterpret_cast<void*>(&H_Receive), reinterpret_cast<void**>(&o_Receive)},
        {"SteamAPI_ISteamNetworkingSockets_CloseConnection", reinterpret_cast<void*>(&H_Close), reinterpret_cast<void**>(&o_Close)},
        {"SteamAPI_ISteamNetworkingUtils_SetGlobalCallback_SteamNetConnectionStatusChanged", reinterpret_cast<void*>(&H_SetGlobalCb), reinterpret_cast<void**>(&o_SetGlobalCb)},
    };
    HMODULE exe = GetModuleHandleW(nullptr);
    int n = PatchImports(exe, "steam_api64.dll", hooks, int(std::size(hooks)));
    if (n != int(std::size(hooks))) {
        DT_ERROR("hooked %d of %zu imports; the game's imports changed. The mod is off", n, std::size(hooks));
        // Put back what was changed so the game runs unmodified.
        Hook undo[std::size(hooks)];
        int u = 0;
        for (auto& h : hooks)
            if (*h.original) undo[u++] = {h.name, *h.original, h.original};
        void* scratch[std::size(hooks)];
        for (int i = 0; i < u; ++i) undo[i].original = &scratch[i];
        PatchImports(GetModuleHandleW(nullptr), "steam_api64.dll", undo, u);
        return;
    }
    DT_INFO("ready: dtserver IDs dial by address, other dials go to Steam");
    InstallCrewPatch();
    if (asphaltEnabled) {
        dt::asphalt::Install();
    }

    // The browser's JOIN needs both dispatch imports; without them it still lists servers and
    // copies IDs for the game's JOIN box.
    Hook dispatch[] = {
        {"SteamAPI_ManualDispatch_GetNextCallback", reinterpret_cast<void*>(&H_GetNextCallback), reinterpret_cast<void**>(&o_GetNextCallback)},
        {"SteamAPI_ManualDispatch_FreeLastCallback", reinterpret_cast<void*>(&H_FreeLastCallback), reinterpret_cast<void**>(&o_FreeLastCallback)},
    };
    int d = PatchImports(exe, "steam_api64.dll", dispatch, int(std::size(dispatch)));
    if (d == int(std::size(dispatch))) {
        dt::client::BrowserSetJoinHook(true);
    } else {
        DT_WARN("hooked %d of 2 Steam dispatch imports; the browser cannot join, only copy IDs", d);
        if (d) {  // put back the one that was changed
            Hook undo[2];
            int u = 0;
            void* scratch[2];
            for (auto& h : dispatch)
                if (*h.original) {
                    undo[u] = {h.name, *h.original, &scratch[u]};
                    ++u;
                }
            PatchImports(exe, "steam_api64.dll", undo, u);
        }
    }
    g_chatEnabled = chat.enabled;
    dt::client::BrowserStart(browser);
    dt::client::ChatStart(chat, SendChatMessage);
    dt::client::SwitcherInstall(switcher);
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) Init();
    return TRUE;
}
