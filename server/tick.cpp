// The server loop, driven by the game calling SteamAPI_ManualDispatch_RunFrame every frame.
#include <windows.h>

#include <cstring>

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

    if (Cfg().autosaveMinutes > 0 && !g_autosaveWarned) {
        g_autosaveWarned = true;
        DT_WARN("autosave: interval_min is set, but the save routine is not mapped yet (RE ledger Q5); no autosave");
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
