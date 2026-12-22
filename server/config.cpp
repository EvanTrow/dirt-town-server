#include <windows.h>

#include <algorithm>
#include <fstream>
#include <regex>
#include <sstream>

#include "../common/log.h"
#include "../common/toml_lite.h"
#include "server.h"

namespace dt::srv {

Config& Cfg() {
    static Config c;
    return c;
}

std::string ResolvePath(const std::string& p) {
    if (p.empty()) return p;
    if (p.size() > 1 && (p[1] == ':' || p[0] == '\\' || p[0] == '/')) return p;
    return Cfg().baseDir + p;
}

static std::string ExeDir() {
    char buf[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string s(buf, n);
    auto slash = s.find_last_of("\\/");
    return slash == std::string::npos ? std::string() : s.substr(0, slash + 1);
}

// <library>/steamapps/common/<game>/ -> <library>/steamapps/appmanifest_<appid>.acf
static int ReadManifestBuildId(const std::string& baseDir, std::uint32_t appId) {
    std::string dir = baseDir;
    for (int up = 0; up < 2; ++up) {
        if (!dir.empty()) dir.pop_back();
        auto slash = dir.find_last_of("\\/");
        if (slash == std::string::npos) return 0;
        dir = dir.substr(0, slash + 1);
    }
    std::ifstream f(dir + "appmanifest_" + std::to_string(appId) + ".acf");
    if (!f) return 0;
    std::stringstream ss;
    ss << f.rdbuf();
    std::smatch m;
    std::string text = ss.str();
    if (std::regex_search(text, m, std::regex("\"buildid\"\\s+\"(\\d+)\""))) return std::stoi(m[1]);
    return 0;
}

bool LoadConfig(std::string* error) {
    Config& c = Cfg();
    c.baseDir = ExeDir();
    char envPath[MAX_PATH] = {};
    std::string path = GetEnvironmentVariableA("DTSERVER_CONFIG", envPath, MAX_PATH) ? std::string(envPath)
                                                                                       : c.baseDir + "dtserver.toml";
    auto doc = toml::ParseFile(path, error);
    if (!doc) return false;

    const auto& s = doc->Get("server");
    c.name = s.GetString("name", c.name);
    c.publicIp = s.GetString("public_ip", c.publicIp);
    c.bindIp = s.GetString("bind_ip", c.bindIp);
    c.gamePort = int(s.GetInt("game_port", c.gamePort));
    c.infoPort = int(s.GetInt("info_port", c.infoPort));
    c.controlPort = int(s.GetInt("control_port", c.controlPort));
    c.controlPassword = s.GetString("control_password", c.controlPassword);
    c.motd = s.GetString("motd", c.motd);
    c.chatPrefix = s.GetString("chat_prefix", c.chatPrefix);
    if (c.chatPrefix.empty()) c.chatPrefix = "Server";
    if (c.chatPrefix.size() > 32) c.chatPrefix.resize(32);
    c.playerCap = int(s.GetInt("player_cap", c.playerCap));
    c.hideServer = s.GetBool("hide_server", c.hideServer);
    c.banFile = s.GetString("ban_file", c.banFile);
    c.whitelistEnabled = s.GetBool("whitelist", c.whitelistEnabled);
    c.whitelistFile = s.GetString("whitelist_file", c.whitelistFile);
    c.logFile = s.GetString("log_file", c.logFile);
    c.logMaxMb = int(s.GetInt("log_max_mb", c.logMaxMb));
    c.gnsDll = s.GetString("gns_dll", c.gnsDll);
    c.stdinConsole = s.GetBool("stdin_console", c.stdinConsole);
    c.dataDir = s.GetString("data_dir", c.dataDir);
    // Keep an experimental native run away from the working direct-IP game's saves.
    const auto marker = GetFileAttributesA(ResolvePath("steam-native/enable").c_str());
    c.nativeSteam = marker != INVALID_FILE_ATTRIBUTES && !(marker & FILE_ATTRIBUTE_DIRECTORY);
    if (c.nativeSteam) c.dataDir = "serverdata-native";

    const auto& st = doc->Get("steam");
    c.appId = std::uint32_t(st.GetInt("app_id", c.appId));
    c.buildId = int(st.GetInt("build_id", c.buildId));
    c.betaName = st.GetString("beta_name", c.betaName);
    c.language = st.GetString("language", c.language);

    const auto& n = doc->Get("net");
    c.mapAddressOnlyPlayers = n.GetBool("map_address_only_players", c.mapAddressOnlyPlayers);
    c.connectTimeoutMs = int(n.GetInt("connect_timeout_ms", c.connectTimeoutMs));
    c.connectedTimeoutMs = int(n.GetInt("connected_timeout_ms", c.connectedTimeoutMs));
    c.sendRateMin = std::max(0, int(n.GetInt("send_rate_min", c.sendRateMin)));
    c.sendRateMax = std::max(0, int(n.GetInt("send_rate_max", c.sendRateMax)));
    c.sendBufferSize = std::max(0, int(n.GetInt("send_buffer_size", c.sendBufferSize)));
    c.nagleTimeUs = std::clamp(int(n.GetInt("nagle_time_us", c.nagleTimeUs)), -1, 100000);

    const auto& a = doc->Get("autohost");
    c.autohost = a.GetBool("enabled", c.autohost);
    c.autohostDelayS = int(a.GetInt("start_delay_s", c.autohostDelayS));
    c.autohostStepMs = int(a.GetInt("step_delay_ms", c.autohostStepMs));
    c.autohostRetryS = int(a.GetInt("retry_after_s", c.autohostRetryS));
    c.autohostSteps = a.GetStrings("steps");
    c.autohostRecord = a.GetBool("record", c.autohostRecord);

    c.autosaveMinutes = int(doc->Get("autosave").GetInt("interval_min", c.autosaveMinutes));

    const auto& h = doc->Get("host");
    c.hostSite = h.GetString("site", c.hostSite);
    c.hostSave = h.GetString("save", c.hostSave);

    const auto& r = doc->Get("render");
    c.offscreen = r.GetBool("offscreen", c.offscreen);
    c.draw = r.GetBool("draw", c.draw);
    c.maxFps = int(r.GetInt("max_fps", c.maxFps));
    c.idleFps = int(r.GetInt("idle_fps", c.idleFps));
    c.lowSettings = r.GetBool("low_settings", c.lowSettings);

    const auto& mp = doc->Get("map");
    c.mapEnabled = mp.GetBool("enabled", c.mapEnabled);
    c.mapIntervalS = std::max(1, int(mp.GetInt("interval_s", c.mapIntervalS)));
    c.mapGroundIntervalS = std::max(1, int(mp.GetInt("ground_interval_s", c.mapGroundIntervalS)));
    c.mapGroundCellM = std::clamp(mp.GetFloat("ground_cell_m", c.mapGroundCellM), 0.25, 8.0);

    const auto& msg = doc->Get("messages");
    c.autoMsgEnabled = msg.GetBool("enabled", c.autoMsgEnabled);
    c.autoMsgRandom = msg.GetBool("random", c.autoMsgRandom);
    c.autoMsgIntervalMin = std::clamp(int(msg.GetInt("interval_min", c.autoMsgIntervalMin)), 1, 1440);
    c.autoMessages = msg.GetStrings("list");

    if (c.publicIp.empty()) {
        if (error) *error = "[server] public_ip is required: it is the address players reach and goes into the server ID";
        return false;
    }
    auto ep = ParseEndpoint(c.publicIp, std::uint16_t(c.gamePort));
    if (!ep || c.gamePort <= 0 || c.gamePort > 65535) {
        if (error) *error = "[server] public_ip must be an IPv4 address and game_port 1..65535";
        return false;
    }
    ep->port = std::uint16_t(c.gamePort);
    c.publicEndpoint = *ep;
    if (c.buildId == 0) c.buildId = ReadManifestBuildId(c.baseDir, c.appId);
    return true;
}

bool NativeSteamRequested() { return Cfg().nativeSteam; }
std::uint64_t ServerSteamId() { return NativeSteamRequested() ? NativeSteamId() : EncodeId(IdKind::Server, Cfg().publicEndpoint); }

}  // namespace dt::srv
