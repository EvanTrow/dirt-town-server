// The server loop, driven by the game calling SteamAPI_ManualDispatch_RunFrame every frame.
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <random>
#include <vector>

#include "../common/log.h"
#include "server.h"

namespace dt::srv {

namespace {
double g_stopAt = -1;
double g_closeAt = -1;
double g_killAt = -1;
std::string g_stopReason;
int g_lastAnnounce = -1;
bool g_autosaveWarned = false;
double g_emptySince = -1;
bool g_inIdleFps = false;
double g_nextAutoMsgAt = -1;
std::size_t g_autoMsgIdx = 0;
std::size_t g_lastRandomIdx = std::size_t(-1);
std::vector<double> g_customMsgNextAt;

// Parses optional "<minutes>|<text>" prefix. Returns (customMinutes, text), where customMinutes == 0 means default.
std::pair<int, std::string> ParseAutoMessage(const std::string& raw) {
    auto bar = raw.find('|');
    if (bar != std::string::npos && bar > 0 && bar <= 4) {
        bool allDigits = true;
        for (std::size_t i = 0; i < bar; ++i) {
            if (!std::isdigit(static_cast<unsigned char>(raw[i]))) {
                allDigits = false;
                break;
            }
        }
        if (allDigits) {
            int mins = std::atoi(raw.substr(0, bar).c_str());
            if (mins > 0) {
                std::string text = raw.substr(bar + 1);
                std::size_t a = text.find_first_not_of(" \t");
                if (a != std::string::npos) text = text.substr(a);
                return {std::clamp(mins, 1, 1440), text};
            }
        }
    }
    return {0, raw};
}

// The game's window is SDL's ("SDL_app"). Offscreen it is hidden, so it is found by its class.
void CloseGameWindow() {
    EnumWindows(
        [](HWND w, LPARAM) -> BOOL {
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid != GetCurrentProcessId() || GetWindow(w, GW_OWNER)) return TRUE;
            char cls[64] = {};
            GetClassNameA(w, cls, sizeof cls);
            if (std::strcmp(cls, "SDL_app") == 0 || IsWindowVisible(w)) PostMessageW(w, WM_CLOSE, 0, 0);
            return TRUE;
        },
        0);
}
}  // namespace

double NowS() {
    static LARGE_INTEGER freq{}, start{};
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return double(now.QuadPart - start.QuadPart) / double(freq.QuadPart);
}

void RequestStop(int seconds, const std::string& reason) {
    // A console timeout can leave the original stop queued. Retries must not
    // postpone a shutdown that has already started.
    if (StopPending()) return;
    g_stopReason = reason;
    g_stopAt = NowS() + seconds;
    g_lastAnnounce = -1;
    NetBroadcastShutdown(seconds, reason);
    DT_INFO("stop: in %d s (%s)", seconds, reason.c_str());
}

bool StopPending() { return g_stopAt >= 0; }

void Tick() {
    NowS();
    ConsolePump();
    NetTick();
    AutohostTick();

    // Idle power-save mode: drop offscreen FPS after 30 s with 0 players, snap back immediately on join.
    if (OffscreenApplied() && Cfg().idleFps > 0 && NetIsHosting()) {
        int activeFps = Cfg().maxFps > 0 ? Cfg().maxFps : 60;
        if (NetPlayerCount() > 0) {
            g_emptySince = -1;
            if (g_inIdleFps) {
                g_inIdleFps = false;
                if (PatchSetFps(activeFps)) DT_INFO("render: player joined -> active %d fps", activeFps);
            }
        } else {
            double now = NowS();
            if (g_emptySince < 0) g_emptySince = now;
            if (!g_inIdleFps && (now - g_emptySince) >= 30.0) {
                g_inIdleFps = true;
                if (PatchSetFps(Cfg().idleFps)) DT_INFO("render: 0 players for 30 s -> idle %d fps", Cfg().idleFps);
            }
        }
    }

    if (Cfg().autosaveMinutes > 0 && !g_autosaveWarned) {
        g_autosaveWarned = true;
        DT_WARN("autosave: interval_min is set, but the save routine is not mapped yet (RE ledger Q5); no autosave");
    }

    // Automatic periodic server announcements (only while hosting and at least 1 player is online).
    if (Cfg().autoMsgEnabled && !Cfg().autoMessages.empty() && NetIsHosting()) {
        double now = NowS();
        const auto& all = Cfg().autoMessages;
        if (g_customMsgNextAt.size() != all.size()) g_customMsgNextAt.assign(all.size(), -1.0);

        std::vector<std::string> sharedPool;
        for (std::size_t i = 0; i < all.size(); ++i) {
            auto [customMin, text] = ParseAutoMessage(all[i]);
            if (text.empty()) continue;
            if (customMin > 0) {
                double period = double(customMin) * 60.0;
                if (g_customMsgNextAt[i] < 0) {
                    g_customMsgNextAt[i] = now + period;
                } else if (now >= g_customMsgNextAt[i]) {
                    if (NetPlayerCount() > 0) NetSay(text);
                    g_customMsgNextAt[i] = now + period;
                }
            } else {
                sharedPool.push_back(text);
            }
        }

        if (!sharedPool.empty()) {
            double period = double(std::max(1, Cfg().autoMsgIntervalMin)) * 60.0;
            if (g_nextAutoMsgAt < 0) {
                g_nextAutoMsgAt = now + period;
            } else if (now >= g_nextAutoMsgAt) {
                if (NetPlayerCount() > 0) {
                    std::size_t pick = 0;
                    if (Cfg().autoMsgRandom && sharedPool.size() > 1) {
                        static std::mt19937 rng{std::random_device{}()};
                        std::uniform_int_distribution<std::size_t> dist(0, sharedPool.size() - 1);
                        pick = dist(rng);
                        if (pick == g_lastRandomIdx) pick = (pick + 1) % sharedPool.size();
                        g_lastRandomIdx = pick;
                    } else {
                        pick = g_autoMsgIdx % sharedPool.size();
                        ++g_autoMsgIdx;
                    }
                    NetSay(sharedPool[pick]);
                }
                g_nextAutoMsgAt = now + period;
            }
        }
    }

    if (g_stopAt < 0) return;
    double now = NowS();
    int left = int(g_stopAt - now + 0.999);
    if (left > 0 && left != g_lastAnnounce && (left == 60 || left == 30 || left == 10 || left == 5)) {
        g_lastAnnounce = left;
        NetSay(g_stopReason + ": " + std::to_string(left) + " s");
    }
    if (now >= g_stopAt && g_closeAt < 0) {
        for (auto& p : NetPlayers()) NetKick(p.conn, g_stopReason);
        g_closeAt = now + 1.5;  // let the kicks flush
    }
    if (g_closeAt >= 0 && now >= g_closeAt && g_killAt < 0) {
        DT_INFO("stop: closing the game window");
        CloseGameWindow();
        g_killAt = now + 20;
    }
    if (g_killAt >= 0 && now >= g_killAt) {
        DT_WARN("stop: the game did not quit within 20 s; ending the process");
        NetShutdown();
        log::Close();
        TerminateProcess(GetCurrentProcess(), 0);
    }
}

}  // namespace dt::srv
