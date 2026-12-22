// dtserver: shared state of the server shim (built as steam_api64.dll).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../common/steam_types.h"
#include "../common/steamid_codec.h"
#include "../common/version.h"

namespace dt::srv {

constexpr const char* kShimVersion = dt::kVersion;  // common/version.h: the client must match it

struct Config {
    // [server]
    std::string name = "Dirt Town dedicated server";
    std::string publicIp;  // required: goes into the server ID players connect with
    std::string bindIp = "0.0.0.0";
    int gamePort = 27015;
    int infoPort = 27016;     // 0 disables the info responder
    int controlPort = 27017;  // loopback TCP admin console; 0 disables
    std::string controlPassword;
    std::string motd;
    std::string chatPrefix = "Server";
    int playerCap = 5;  // total seats including the hidden server player
    bool hideServer = true;  // keep the server's own figure stowed, so players never see it
    std::string banFile = "bans.txt";
    bool whitelistEnabled = false;
    std::string whitelistFile = "whitelist.txt";
    std::string logFile = "dtserver.log";
    int logMaxMb = 20;
    std::string gnsDll = "GameNetworkingSockets.dll";
    bool stdinConsole = true;
    // The game keeps saves, settings and logs under %APPDATA%\Dirt Town. The shim points that
    // at this folder (relative to the exe) so the server's data stays with the server and never
    // mixes with a player's install on the same machine. Empty = leave %APPDATA% alone.
    std::string dataDir = "serverdata";

    // [steam]
    std::uint32_t appId = 5275590;
    int buildId = 0;  // 0 = read from the Steam app manifest if one is found
    std::string betaName;
    std::string language = "english";

    // [net]
    bool mapAddressOnlyPlayers = true;
    bool nativeSteam = false;  // experimental opt-in marker; default transport is unchanged
    int connectTimeoutMs = 10000;
    int connectedTimeoutMs = 20000;
    int sendRateMin = 0;       // bytes/s; 0 = GNS default (e.g. 524288 = 512 KB/s)
    int sendRateMax = 0;       // bytes/s; 0 = GNS default (e.g. 4194304 = 4 MB/s)
    int sendBufferSize = 0;    // bytes;   0 = GNS default (e.g. 4194304 = 4 MB)
    int nagleTimeUs = -1;      // microseconds; -1 = GNS default (5000), 0 = off

    // [autohost]
    bool autohost = false;
    int autohostDelayS = 15;
    int autohostStepMs = 750;
    int autohostRetryS = 0;  // 0 = never retry
    std::vector<std::string> autohostSteps;
    bool autohostRecord = false;  // log the operator's clicks and keys as steps instead of playing

    // [autosave]
    int autosaveMinutes = 0;  // waits on the save routine (RE ledger Q5)

    // [host]: what the server hosts, opened from the game's start-up with no menus (directhost.cpp)
    std::string hostSite;  // a site's stem (data/sites/<stem>/<stem>.toml) or a path; empty = menus
    std::string hostSave;  // empty or "latest" = the site's latest save; "new" = a fresh start;
                           // otherwise a save file name in the saves folder, or a path

    // [render]
    // The game's own offscreen mode (RE ledger Q10): a hidden window, no swapchain, nothing
    // presented, audio to the dummy device. Nobody watches a server, so this is the default.
    bool offscreen = true;
    bool draw = false;  // false: SDL's draw and blit calls do nothing (RE ledger Q10), so
                        // only compute (grains, ground) reaches the GPU; llvmpipe can carry it
    int maxFps = 30;  // offscreen frames a second (the game's own pacing; it runs at most 2 ticks a
                      // frame, so below tick_hz/2 the simulation slows). 0 = the game's 60
    int idleFps = 0;  // offscreen FPS when 0 players are connected for >= 30 s; 0 = disabled
    bool lowSettings = true;  // offscreen: write a small window and the lowest graphics into the
                              // game's settings.machine.toml at start (less memory, less GPU work)

    // [map]: the live site map (worldmap.cpp), written into <data_dir>/dtmap/ for dtmap.py
    bool mapEnabled = true;
    int mapIntervalS = 2;         // machines and players
    int mapGroundIntervalS = 2;   // ground, trees and rocks (written only when they change)
    double mapGroundCellM = 1.0;  // ground sample spacing; coarser on big sites

    // [messages]: automatic periodic server announcements
    bool autoMsgEnabled = false;
    bool autoMsgRandom = false;
    int autoMsgIntervalMin = 30;
    std::vector<std::string> autoMessages;

    // derived
    std::string baseDir;  // folder of the game exe, with trailing slash
    Endpoint publicEndpoint;
};

Config& Cfg();
bool LoadConfig(std::string* error);
std::string ResolvePath(const std::string& p);  // relative to the exe folder

std::uint64_t ServerSteamId();
bool NativeSteamRequested();
std::uint64_t NativeSteamId();

// ---- networking (net.cpp) ------------------------------------------------------------------
struct PlayerRow {
    steam::HSteamNetConnection conn = 0;
    std::uint64_t steamId = 0;
    std::string address;
    std::string name;  // from the mod's hello; empty for players without the mod
    std::string modVersion;
    int state = 0;
    int pingMs = -1;
    float quality = -1;
    double connectedS = 0;
    bool gameAccepted = false;
};

bool NetInit(std::string* error);
void NetShutdown();
bool NetAvailable();
std::vector<PlayerRow> NetPlayers();
int NetPlayerCount();
bool NetKick(steam::HSteamNetConnection conn, const std::string& reason);
void NetSay(const std::string& text);
void NetBroadcastChat(const std::string& sender, const std::string& text);
void NetBroadcastShutdown(int seconds, const std::string& text);
void NetSetMotd(const std::string& motd);
void NetTick();  // from the RunFrame tick
bool NetIsHosting();

// ---- bans & whitelist (bans.cpp) -----------------------------------------------------------
void BansLoad();
bool BansAdd(const std::string& entry, const std::string& note);
bool BansRemove(const std::string& entry);
bool BansMatch(std::uint64_t steamId, std::uint32_t ip);
std::vector<std::string> BansList();

void WhitelistLoad();
bool WhitelistEnabled();
void WhitelistSetEnabled(bool on);
bool WhitelistAdd(const std::string& entry, const std::string& note);
bool WhitelistRemove(const std::string& entry);
bool WhitelistAllowed(std::uint64_t steamId, std::uint32_t ip);
std::vector<std::string> WhitelistList();

// ---- console (console.cpp) -----------------------------------------------------------------
void ConsoleStart();
void ConsoleStop();
// Runs queued commands on the game's main thread.
void ConsolePump();

// ---- info responder (query.cpp) ------------------------------------------------------------
void QueryStart();
void QueryStop();
void QuerySetSite(const std::string& site);
std::string JsonEscape(const std::string& s);
std::string QuerySite();

// ---- patches and startup (patches.cpp, autohost.cpp) ---------------------------------------
struct PatchStatus {
    std::string name;
    bool applied = false;
    std::string detail;
};
void PatchesApply();
std::vector<PatchStatus> PatchesStatus();
bool PatchSetCap(int cap, std::string* detail);
bool PatchSetHide(bool on, std::string* detail);
bool PatchSetFps(int fps);
int CurrentFps();
bool OffscreenApplied();
bool HideApplied();
int CurrentCap();

void AutohostTick();
void DirectHostInstall();      // directhost.cpp, before the window loop starts
bool DirectHostEnabled();
std::string DirectHostState();
std::string GameDataHome();    // <data folder>/Dirt Town/<account id>/ (backslashes), with the slash
void TuneGameSettings();       // [render] low_settings, before the game reads its settings
std::string AutohostState();

// ---- site map (worldmap.cpp) ----------------------------------------------------------------
void MapInstall();                          // from PatchesApply: hooks the per-tick walker pass
std::string MapCommand(const std::string& arg);  // console: map [on|off|now|probe]
std::string MapState();

// ---- lifecycle (tick.cpp) ------------------------------------------------------------------
void Tick();
void RequestStop(int seconds, const std::string& reason);
bool StopPending();
double NowS();

}  // namespace dt::srv
