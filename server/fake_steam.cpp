// The non-networking half of the replacement steam_api64.dll: user, friends, utils, apps, stats,
// UGC, matchmaking (an in-memory lobby) and the manual-dispatch callback queue.
#include <windows.h>

#include <atomic>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../common/log.h"
#include "server.h"

using namespace dt::steam;
namespace srv = dt::srv;

#define DT_EXPORT extern "C" __declspec(dllexport)

namespace {

// Distinct non-null "interface" pointers. The game only passes them back to our flat functions.
struct FakeInterface {
    const char* name;
};
FakeInterface g_user{"ISteamUser"}, g_friends{"ISteamFriends"}, g_utils{"ISteamUtils"}, g_mm{"ISteamMatchmaking"},
    g_stats{"ISteamUserStats"}, g_apps{"ISteamApps"}, g_ugc{"ISteamUGC"};

constexpr HSteamPipe kPipe = 1;
constexpr HSteamUser kUser = 1;

struct Pending {
    int id = 0;
    std::vector<uint8> data;
};

std::mutex g_mu;
std::deque<Pending> g_callbacks;
Pending g_current;  // the callback handed out by GetNextCallback until FreeLastCallback
bool g_haveCurrent = false;
std::map<SteamAPICall_t, Pending> g_results;
SteamAPICall_t g_nextCall = 0x1000;

template <class T>
Pending Make(const T& v) {
    Pending p;
    p.id = T::k_iCallback;
    p.data.resize(sizeof(T));
    std::memcpy(p.data.data(), &v, sizeof(T));
    return p;
}

template <class T>
void PostCallback(const T& v) {
    std::lock_guard lk(g_mu);
    g_callbacks.push_back(Make(v));
}

// Stores a call result and queues the SteamAPICallCompleted_t that tells the game to fetch it.
template <class T>
SteamAPICall_t PostCallResult(const T& v) {
    std::lock_guard lk(g_mu);
    SteamAPICall_t h = g_nextCall++;
    g_results[h] = Make(v);
    SteamAPICallCompleted_t done{};
    done.m_hAsyncCall = h;
    done.m_iCallback = T::k_iCallback;
    done.m_cubParam = sizeof(T);
    g_callbacks.push_back(Make(done));
    return h;
}

// ---- fake lobby ----
struct Lobby {
    uint64 id = 0;
    std::map<std::string, std::string> data;
};
std::map<uint64, Lobby> g_lobbies;
uint32 g_nextLobby = 1;

std::map<std::string, int32> g_stats32;
std::map<std::string, bool> g_achievements;

std::atomic<bool> g_initDone{false};
std::once_flag g_initOnce;
bool g_initOk = false;

void EnsureInit() {
    std::call_once(g_initOnce, [] {
        std::string err;
        bool cfgOk = srv::LoadConfig(&err);
        auto& c = srv::Cfg();
        dt::log::Open(srv::ResolvePath(c.logFile), std::size_t(c.logMaxMb) * 1024 * 1024, true);
        DT_INFO("dtserver %s starting in %s", srv::kShimVersion, c.baseDir.c_str());
        if (!cfgOk) {
            DT_ERROR("config: %s", err.c_str());
            g_initOk = false;
            g_initDone = true;
            return;
        }
        DT_INFO("app %u, build id %d, beta '%s'", c.appId, c.buildId, c.betaName.c_str());
        srv::BansLoad();
        srv::WhitelistLoad();
        srv::PatchesApply();
        std::string netErr;
        if (!srv::NetInit(&netErr)) {
            DT_ERROR("networking unavailable: %s", netErr.c_str());
            if (srv::NativeSteamRequested()) { g_initDone = true; return; }
        }
        DT_INFO("server '%s' at %s, server id %llu (players join with +connect %llu)", c.name.c_str(),
                dt::FormatEndpoint(c.publicEndpoint).c_str(), srv::ServerSteamId(), srv::ServerSteamId());
        srv::QueryStart();
        srv::ConsoleStart();
        g_initOk = true;
        g_initDone = true;
    });
}

}  // namespace

namespace dt::srv {
void InstallDataDirHook();  // datadir.cpp
void EnsureInitFromHook() { EnsureInit(); }
}  // namespace dt::srv

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) srv::InstallDataDirHook();
    return TRUE;
}

// ---- init and shutdown ---------------------------------------------------------------------

DT_EXPORT const char* DtServerShimVersion() { return srv::kShimVersion; }

DT_EXPORT bool SteamAPI_RestartAppIfNecessary(uint32) {
    EnsureInit();
    return false;
}

DT_EXPORT int SteamInternal_SteamAPI_Init(const char* /*versions*/, char* errMsg) {
    EnsureInit();
    if (!g_initOk) {
        if (errMsg) std::strcpy(errMsg, "dtserver: bad configuration, see dtserver.log");
        return k_ESteamAPIInitResult_FailedGeneric;
    }
    return k_ESteamAPIInitResult_OK;
}

DT_EXPORT void SteamAPI_Shutdown() {
    DT_INFO("SteamAPI_Shutdown: the game is closing");
    srv::ConsoleStop();
    srv::QueryStop();
    srv::NetShutdown();
    dt::log::Close();
}

DT_EXPORT HSteamPipe SteamAPI_GetHSteamPipe() { return kPipe; }

// ---- manual dispatch -----------------------------------------------------------------------

DT_EXPORT void SteamAPI_ManualDispatch_Init() {}

DT_EXPORT void SteamAPI_ManualDispatch_RunFrame(HSteamPipe) {
    if (g_initOk) srv::Tick();
}

DT_EXPORT bool SteamAPI_ManualDispatch_GetNextCallback(HSteamPipe, CallbackMsg_t* out) {
    std::lock_guard lk(g_mu);
    if (g_haveCurrent || g_callbacks.empty() || !out) return false;
    g_current = std::move(g_callbacks.front());
    g_callbacks.pop_front();
    g_haveCurrent = true;
    out->m_hSteamUser = kUser;
    out->m_iCallback = g_current.id;
    out->m_pubParam = g_current.data.data();
    out->m_cubParam = int(g_current.data.size());
    return true;
}

DT_EXPORT void SteamAPI_ManualDispatch_FreeLastCallback(HSteamPipe) {
    std::lock_guard lk(g_mu);
    g_haveCurrent = false;
    g_current = {};
}

DT_EXPORT bool SteamAPI_ManualDispatch_GetAPICallResult(HSteamPipe, SteamAPICall_t call, void* out, int cb,
                                                        int expected, bool* failed) {
    std::lock_guard lk(g_mu);
    auto it = g_results.find(call);
    if (it == g_results.end()) {
        if (failed) *failed = true;
        return false;
    }
    bool ok = it->second.id == expected && out && cb >= int(it->second.data.size());
    if (ok) std::memcpy(out, it->second.data.data(), it->second.data.size());
    if (failed) *failed = !ok;
    if (!ok) DT_WARN("GetAPICallResult: call %llu holds callback %d, the game expected %d", call, it->second.id, expected);
    g_results.erase(it);
    return ok;
}

// ---- user, friends, utils, apps ------------------------------------------------------------

DT_EXPORT void* SteamAPI_SteamUser_v023() { return &g_user; }
DT_EXPORT uint64 SteamAPI_ISteamUser_GetSteamID(void*) { return srv::ServerSteamId(); }

DT_EXPORT void* SteamAPI_SteamFriends_v017() { return &g_friends; }
DT_EXPORT const char* SteamAPI_ISteamFriends_GetPersonaName(void*) { return srv::Cfg().name.c_str(); }
DT_EXPORT void SteamAPI_ISteamFriends_ActivateGameOverlayToWebPage(void*, const char* url, int) {
    DT_INFO("overlay web page ignored: %s", url ? url : "");
}
DT_EXPORT void SteamAPI_ISteamFriends_ActivateGameOverlayToStore(void*, AppId_t, int) {}
DT_EXPORT bool SteamAPI_ISteamFriends_SetRichPresence(void*, const char* key, const char* value) {
    if (key && std::strcmp(key, "status") == 0 && value) srv::QuerySetSite(value);
    return true;
}

DT_EXPORT void* SteamAPI_SteamUtils_v010() { return &g_utils; }
DT_EXPORT uint32 SteamAPI_ISteamUtils_GetAppID(void*) { return srv::Cfg().appId; }
DT_EXPORT bool SteamAPI_ISteamUtils_IsOverlayEnabled(void*) { return false; }
DT_EXPORT bool SteamAPI_ISteamUtils_IsSteamRunningOnSteamDeck(void*) { return false; }

DT_EXPORT void* SteamAPI_SteamApps_v008() { return &g_apps; }
DT_EXPORT const char* SteamAPI_ISteamApps_GetCurrentGameLanguage(void*) { return srv::Cfg().language.c_str(); }
DT_EXPORT bool SteamAPI_ISteamApps_GetCurrentBetaName(void*, char* name, int cb) {
    const auto& beta = srv::Cfg().betaName;
    if (beta.empty() || !name || cb <= 0) return false;
    strncpy_s(name, cb, beta.c_str(), _TRUNCATE);
    return true;
}
DT_EXPORT int SteamAPI_ISteamApps_GetAppBuildId(void*) { return srv::Cfg().buildId; }
DT_EXPORT bool SteamAPI_ISteamApps_BIsSubscribedApp(void*, AppId_t appId) { return appId == srv::Cfg().appId; }
DT_EXPORT bool SteamAPI_ISteamApps_BIsSubscribedFromFamilySharing(void*) { return false; }
DT_EXPORT uint32 SteamAPI_ISteamApps_GetAppInstallDir(void*, AppId_t, char* folder, uint32 cb) {
    if (!folder || cb == 0) return 0;
    char exePath[MAX_PATH]{};
    DWORD n = GetModuleFileNameA(nullptr, exePath, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        folder[0] = '\0';
        return 0;
    }
    char* slash = std::strrchr(exePath, '\\');
    if (slash) *slash = '\0';
    size_t len = std::strlen(exePath);
    if (len + 1 > cb) {
        folder[0] = '\0';
        return 0;
    }
    std::memcpy(folder, exePath, len + 1);
    return static_cast<uint32>(len + 1);
}

// ---- matchmaking: one in-memory lobby per CreateLobby ---------------------------------------

DT_EXPORT void* SteamAPI_SteamMatchmaking_v009() { return &g_mm; }

DT_EXPORT SteamAPICall_t SteamAPI_ISteamMatchmaking_CreateLobby(void*, int type, int maxMembers) {
    uint64 id;
    {
        std::lock_guard lk(g_mu);
        id = (uint64(1) << 56) | (uint64(8) << 52) | (uint64(0x40000) << 32) | g_nextLobby++;
        g_lobbies[id].id = id;
    }
    DT_INFO("lobby: created %llu (type %d, %d members) in memory", id, type, maxMembers);
    LobbyCreated_t created{};
    created.m_eResult = k_EResultOK;
    created.m_ulSteamIDLobby = id;
    SteamAPICall_t h = PostCallResult(created);
    LobbyEnter_t enter{};
    enter.m_ulSteamIDLobby = id;
    enter.m_EChatRoomEnterResponse = 1;
    PostCallback(enter);
    return h;
}

DT_EXPORT SteamAPICall_t SteamAPI_ISteamMatchmaking_JoinLobby(void*, uint64 lobby) {
    // A server never joins another lobby. Answer with "does not exist" (2).
    DT_WARN("lobby: the server was asked to join lobby %llu; refused", lobby);
    LobbyEnter_t enter{};
    enter.m_ulSteamIDLobby = lobby;
    enter.m_EChatRoomEnterResponse = 2;
    return PostCallResult(enter);
}

DT_EXPORT void SteamAPI_ISteamMatchmaking_LeaveLobby(void*, uint64 lobby) {
    std::lock_guard lk(g_mu);
    g_lobbies.erase(lobby);
}

DT_EXPORT const char* SteamAPI_ISteamMatchmaking_GetLobbyData(void*, uint64 lobby, const char* key) {
    std::lock_guard lk(g_mu);
    auto it = g_lobbies.find(lobby);
    if (it == g_lobbies.end() || !key) return "";
    auto kv = it->second.data.find(key);
    return kv == it->second.data.end() ? "" : kv->second.c_str();
}

DT_EXPORT bool SteamAPI_ISteamMatchmaking_SetLobbyData(void*, uint64 lobby, const char* key, const char* value) {
    if (!key || !value) return false;
    {
        std::lock_guard lk(g_mu);
        auto it = g_lobbies.find(lobby);
        if (it == g_lobbies.end()) return false;
        it->second.data[key] = value;
    }
    DT_INFO("lobby: %s = %s", key, value);
    LobbyDataUpdate_t upd{};
    upd.m_ulSteamIDLobby = lobby;
    upd.m_ulSteamIDMember = lobby;
    upd.m_bSuccess = 1;
    PostCallback(upd);
    return true;
}

// ---- user stats: kept in memory, never reported ---------------------------------------------

DT_EXPORT void* SteamAPI_SteamUserStats_v012() { return &g_stats; }
DT_EXPORT bool SteamAPI_ISteamUserStats_RequestCurrentStats(void*) {
    UserStatsReceived_t r{};
    r.m_nGameID = srv::Cfg().appId;
    r.m_eResult = k_EResultOK;
    r.m_steamIDUser = srv::ServerSteamId();
    PostCallback(r);
    return true;
}
DT_EXPORT bool SteamAPI_ISteamUserStats_GetStatInt32(void*, const char* name, int32* out) {
    if (!name || !out) return false;
    std::lock_guard lk(g_mu);
    *out = g_stats32[name];
    return true;
}
DT_EXPORT bool SteamAPI_ISteamUserStats_SetStatInt32(void*, const char* name, int32 v) {
    if (!name) return false;
    std::lock_guard lk(g_mu);
    g_stats32[name] = v;
    return true;
}
DT_EXPORT bool SteamAPI_ISteamUserStats_GetAchievement(void*, const char* name, bool* achieved) {
    if (!name || !achieved) return false;
    std::lock_guard lk(g_mu);
    *achieved = g_achievements[name];
    return true;
}
DT_EXPORT bool SteamAPI_ISteamUserStats_SetAchievement(void*, const char* name) {
    if (!name) return false;
    std::lock_guard lk(g_mu);
    g_achievements[name] = true;
    return true;
}
DT_EXPORT bool SteamAPI_ISteamUserStats_StoreStats(void*) {
    UserStatsStored_t r{};
    r.m_nGameID = srv::Cfg().appId;
    r.m_eResult = k_EResultOK;
    PostCallback(r);
    return true;
}

// ---- UGC: the server has no subscriptions; Workshop sites are copied in as local sites -----

DT_EXPORT void* SteamAPI_SteamUGC_v018() { return &g_ugc; }
DT_EXPORT SteamAPICall_t SteamAPI_ISteamUGC_CreateItem(void*, AppId_t, int) { return k_uAPICallInvalid; }
DT_EXPORT UGCUpdateHandle_t SteamAPI_ISteamUGC_StartItemUpdate(void*, AppId_t, PublishedFileId_t) { return 0; }
DT_EXPORT bool SteamAPI_ISteamUGC_SetItemTitle(void*, UGCUpdateHandle_t, const char*) { return false; }
DT_EXPORT bool SteamAPI_ISteamUGC_SetItemDescription(void*, UGCUpdateHandle_t, const char*) { return false; }
DT_EXPORT bool SteamAPI_ISteamUGC_SetItemVisibility(void*, UGCUpdateHandle_t, int) { return false; }
DT_EXPORT bool SteamAPI_ISteamUGC_SetItemTags(void*, UGCUpdateHandle_t, const void*, bool) { return false; }
DT_EXPORT bool SteamAPI_ISteamUGC_RemoveItemKeyValueTags(void*, UGCUpdateHandle_t, const char*) { return false; }
DT_EXPORT bool SteamAPI_ISteamUGC_AddItemKeyValueTag(void*, UGCUpdateHandle_t, const char*, const char*) {
    return false;
}
DT_EXPORT bool SteamAPI_ISteamUGC_SetItemContent(void*, UGCUpdateHandle_t, const char*) { return false; }
DT_EXPORT bool SteamAPI_ISteamUGC_SetItemPreview(void*, UGCUpdateHandle_t, const char*) { return false; }
DT_EXPORT bool SteamAPI_ISteamUGC_AddItemPreviewFile(void*, UGCUpdateHandle_t, const char*, int) { return false; }
DT_EXPORT SteamAPICall_t SteamAPI_ISteamUGC_SubmitItemUpdate(void*, UGCUpdateHandle_t, const char*) {
    return k_uAPICallInvalid;
}
DT_EXPORT UGCQueryHandle_t SteamAPI_ISteamUGC_CreateQueryAllUGCRequestPage(void*, int, int, AppId_t, AppId_t, uint32) {
    return k_UGCQueryHandleInvalid;
}
DT_EXPORT UGCQueryHandle_t SteamAPI_ISteamUGC_CreateQueryUGCDetailsRequest(void*, PublishedFileId_t*, uint32) {
    return k_UGCQueryHandleInvalid;
}
DT_EXPORT SteamAPICall_t SteamAPI_ISteamUGC_SendQueryUGCRequest(void*, UGCQueryHandle_t) {
    return k_uAPICallInvalid;
}
DT_EXPORT bool SteamAPI_ISteamUGC_GetQueryUGCResult(void*, UGCQueryHandle_t, uint32, void*) { return false; }
DT_EXPORT bool SteamAPI_ISteamUGC_GetQueryFirstUGCKeyValueTag(void*, UGCQueryHandle_t, uint32, const char*, char* val,
                                                              uint32 cb) {
    if (val && cb > 0) val[0] = '\0';
    return false;
}
DT_EXPORT bool SteamAPI_ISteamUGC_SetReturnKeyValueTags(void*, UGCQueryHandle_t, bool) { return false; }
DT_EXPORT bool SteamAPI_ISteamUGC_AddRequiredKeyValueTag(void*, UGCQueryHandle_t, const char*, const char*) {
    return false;
}
DT_EXPORT bool SteamAPI_ISteamUGC_ReleaseQueryUGCRequest(void*, UGCQueryHandle_t) { return true; }
DT_EXPORT uint32 SteamAPI_ISteamUGC_GetNumSubscribedItems(void*, bool) { return 0; }
DT_EXPORT uint32 SteamAPI_ISteamUGC_GetSubscribedItems(void*, PublishedFileId_t*, uint32, bool) { return 0; }
DT_EXPORT uint32 SteamAPI_ISteamUGC_GetItemState(void*, PublishedFileId_t) { return 0; }
DT_EXPORT bool SteamAPI_ISteamUGC_GetItemInstallInfo(void*, PublishedFileId_t, uint64*, char*, uint32, uint32*) {
    return false;
}
DT_EXPORT bool SteamAPI_ISteamUGC_GetItemDownloadInfo(void*, PublishedFileId_t, uint64* dl, uint64* total) {
    if (dl) *dl = 0;
    if (total) *total = 0;
    return false;
}
DT_EXPORT bool SteamAPI_ISteamUGC_DownloadItem(void*, PublishedFileId_t, bool) { return false; }
DT_EXPORT SteamAPICall_t SteamAPI_ISteamUGC_AddDependency(void*, PublishedFileId_t, PublishedFileId_t) {
    return k_uAPICallInvalid;
}
