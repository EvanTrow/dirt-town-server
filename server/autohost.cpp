// Starts hosting after launch by playing a short input script into the game's own window.
//
// The release build parses no --host flag (RE ledger Q4), so until a direct call into the
// hosting path is mapped, the server opens its session the way a player does: through the
// menus. The script is configured in [autohost] and stops as soon as the game starts hosting.
//
// Steps:
//   "key:NAME"       press and release a key: RETURN, ESCAPE, TAB, SPACE, UP, DOWN, LEFT, RIGHT,
//                    F1..F12, or one letter or digit
//   "click:X,Y"      left click at client coordinates; values up to 1.0 are fractions of the
//                    window's client area, larger values are pixels
//   "text:STRING"    type characters
//   "wait:MS"        wait before the next step
//
// With `record = true` nothing is played. Instead a message hook on the game window's thread
// writes the operator's left clicks, keys and typed text as steps, with waits for the pauses
// between them. Host by hand (over VNC in Docker); once the game hosts, the script is written
// to autohost-recorded.toml next to the exe, ready to paste into [autohost].
#include <windows.h>
#include <windowsx.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>

#include "../common/log.h"
#include "server.h"

namespace dt::srv {

namespace {

enum class State { Waiting, Running, Done, Failed, Off };
State g_state = State::Waiting;
std::size_t g_step = 0;
double g_next = 0;
double g_failedAt = 0;
std::string g_note;

HWND FindGameWindow() {
    struct Ctx {
        DWORD pid;
        HWND found;
    } ctx{GetCurrentProcessId(), nullptr};
    EnumWindows(
        [](HWND w, LPARAM p) -> BOOL {
            auto c = reinterpret_cast<Ctx*>(p);
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid != c->pid || GetWindow(w, GW_OWNER)) return TRUE;
            char cls[64] = {};
            GetClassNameA(w, cls, sizeof cls);
            if (std::strcmp(cls, "SDL_app") == 0 || IsWindowVisible(w)) {  // offscreen it is hidden
                c->found = w;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

UINT KeyCode(const std::string& name) {
    static const std::map<std::string, UINT> named = {
        {"RETURN", VK_RETURN}, {"ENTER", VK_RETURN}, {"ESCAPE", VK_ESCAPE}, {"ESC", VK_ESCAPE},
        {"TAB", VK_TAB},       {"SPACE", VK_SPACE},  {"UP", VK_UP},         {"DOWN", VK_DOWN},
        {"LEFT", VK_LEFT},     {"RIGHT", VK_RIGHT},  {"BACK", VK_BACK},     {"DELETE", VK_DELETE},
        {"HOME", VK_HOME},     {"END", VK_END},      {"PGUP", VK_PRIOR},    {"PGDN", VK_NEXT},
    };
    if (auto it = named.find(name); it != named.end()) return it->second;
    if (name.size() >= 2 && name[0] == 'F') {
        int n = std::atoi(name.c_str() + 1);
        if (n >= 1 && n <= 12) return VK_F1 + UINT(n - 1);
    }
    if (name.size() == 1 && std::isalnum((unsigned char)name[0])) return UINT(std::toupper((unsigned char)name[0]));
    return 0;
}

void PressKey(HWND w, UINT vk) {
    UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    bool ext = vk == VK_UP || vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_HOME || vk == VK_END ||
               vk == VK_PRIOR || vk == VK_NEXT || vk == VK_DELETE;
    LPARAM down = 1 | (LPARAM(scan) << 16) | (ext ? (1 << 24) : 0);
    LPARAM up = down | (LPARAM(1) << 30) | (LPARAM(1) << 31);
    PostMessageW(w, WM_KEYDOWN, vk, down);
    PostMessageW(w, WM_KEYUP, vk, up);
}

void Click(HWND w, double x, double y) {
    RECT rc;
    GetClientRect(w, &rc);
    int px = x <= 1.0 ? int(x * (rc.right - rc.left)) : int(x);
    int py = y <= 1.0 ? int(y * (rc.bottom - rc.top)) : int(y);
    LPARAM pos = MAKELPARAM(px, py);
    PostMessageW(w, WM_MOUSEMOVE, 0, pos);
    PostMessageW(w, WM_LBUTTONDOWN, MK_LBUTTON, pos);
    PostMessageW(w, WM_LBUTTONUP, 0, pos);
}

// Runs one step; returns the delay in ms before the next one.
int RunStep(HWND w, const std::string& step) {
    const int defaultDelay = Cfg().autohostStepMs;
    auto colon = step.find(':');
    std::string verb = step.substr(0, colon);
    std::string arg = colon == std::string::npos ? "" : step.substr(colon + 1);
    if (verb == "wait") return std::atoi(arg.c_str());
    if (verb == "key") {
        UINT vk = KeyCode(arg);
        if (!vk) DT_WARN("autohost: unknown key '%s'", arg.c_str());
        else PressKey(w, vk);
    } else if (verb == "click") {
        double x = 0, y = 0;
        if (std::sscanf(arg.c_str(), "%lf,%lf", &x, &y) != 2) DT_WARN("autohost: bad click '%s'", arg.c_str());
        else Click(w, x, y);
    } else if (verb == "text") {
        for (char ch : arg) PostMessageW(w, WM_CHAR, WPARAM((unsigned char)ch), 1);
    } else {
        DT_WARN("autohost: unknown step '%s'", step.c_str());
    }
    return defaultDelay;
}

// ---- recording --------------------------------------------------------------------------------

struct Recorder {
    std::mutex mu;
    HHOOK hook = nullptr;
    HWND window = nullptr;
    std::vector<std::string> steps;
    std::string text;          // typed characters not yet written as a step
    ULONGLONG textStartMs = 0;  // when the first of them was typed
    ULONGLONG lastStepMs = 0;  // when the previous step happened
    unsigned rawInput = 0;     // WM_INPUT seen: the game may read raw input, which posted clicks miss
    bool rawWarned = false;
    bool written = false;
} g_rec;

std::string KeyName(UINT vk) {
    static const std::map<UINT, std::string> names = {
        {VK_RETURN, "RETURN"}, {VK_ESCAPE, "ESCAPE"}, {VK_TAB, "TAB"},     {VK_SPACE, "SPACE"},
        {VK_UP, "UP"},         {VK_DOWN, "DOWN"},     {VK_LEFT, "LEFT"},   {VK_RIGHT, "RIGHT"},
        {VK_BACK, "BACK"},     {VK_DELETE, "DELETE"}, {VK_HOME, "HOME"},   {VK_END, "END"},
        {VK_PRIOR, "PGUP"},    {VK_NEXT, "PGDN"},
    };
    if (auto it = names.find(vk); it != names.end()) return it->second;
    if (vk >= VK_F1 && vk <= VK_F12) return "F" + std::to_string(vk - VK_F1 + 1);
    return {};
}

// Callers hold g_rec.mu.
void AddStep(const std::string& step, ULONGLONG atMs) {
    const int stepMs = Cfg().autohostStepMs;
    if (!g_rec.steps.empty() || g_rec.lastStepMs) {
        long long gap = (long long)(atMs - g_rec.lastStepMs) - stepMs;
        if (gap > 250) {
            long long wait = (gap + 249) / 250 * 250;  // round up to 250 ms; menus load at their own pace
            g_rec.steps.push_back("wait:" + std::to_string(wait));
            DT_INFO("autohost record: \"%s\"", g_rec.steps.back().c_str());
        }
    }
    g_rec.steps.push_back(step);
    g_rec.lastStepMs = atMs;
    DT_INFO("autohost record: \"%s\"", step.c_str());
}

void FlushText() {
    if (g_rec.text.empty()) return;
    std::string t;
    t.swap(g_rec.text);
    AddStep("text:" + t, g_rec.textStartMs);
}

bool OurWindow(HWND h) { return h && (h == g_rec.window || IsChild(g_rec.window, h)); }

LRESULT CALLBACK RecordProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && wParam == PM_REMOVE) {
        const MSG* m = reinterpret_cast<const MSG*>(lParam);
        if (OurWindow(m->hwnd)) {
            std::lock_guard<std::mutex> lock(g_rec.mu);
            ULONGLONG now = GetTickCount64();
            switch (m->message) {
                case WM_LBUTTONDOWN: {
                    RECT rc;
                    GetClientRect(g_rec.window, &rc);
                    int w = rc.right - rc.left, h = rc.bottom - rc.top;
                    if (w > 0 && h > 0) {
                        // The click lands in the window under the cursor; map child coordinates.
                        POINT pt{GET_X_LPARAM(m->lParam), GET_Y_LPARAM(m->lParam)};
                        if (m->hwnd != g_rec.window) MapWindowPoints(m->hwnd, g_rec.window, &pt, 1);
                        FlushText();
                        char buf[64];
                        std::snprintf(buf, sizeof buf, "click:%.3f,%.3f", double(pt.x) / w, double(pt.y) / h);
                        AddStep(buf, now);
                    }
                    break;
                }
                case WM_RBUTTONDOWN:
                case WM_MBUTTONDOWN:
                    DT_WARN("autohost record: only left clicks can be replayed; this click is not recorded");
                    break;
                case WM_KEYDOWN:
                case WM_SYSKEYDOWN: {
                    if (m->lParam & (LPARAM(1) << 30)) break;  // auto-repeat
                    UINT vk = UINT(m->wParam);
                    if (vk == VK_SPACE || std::isalnum(int(vk))) break;  // arrives as WM_CHAR text
                    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LSHIFT ||
                        vk == VK_RSHIFT || vk == VK_CAPITAL)
                        break;
                    std::string name = KeyName(vk);
                    FlushText();
                    if (name.empty()) DT_WARN("autohost record: key 0x%02X can't be replayed; not recorded", vk);
                    else AddStep("key:" + name, now);
                    break;
                }
                case WM_CHAR: {
                    unsigned ch = unsigned(m->wParam);
                    if (ch >= 32 && ch < 127) {
                        if (g_rec.text.empty()) g_rec.textStartMs = now;
                        g_rec.text.push_back(char(ch));
                    }
                    break;
                }
                case WM_INPUT:
                    if (++g_rec.rawInput >= 20 && !g_rec.rawWarned) {
                        g_rec.rawWarned = true;
                        DT_WARN("autohost record: the game reads raw input (WM_INPUT); if clicks show up here "
                                "but replay doesn't work, the menus listen to raw input, which posted clicks miss");
                    }
                    break;
            }
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

void WriteRecording() {
    std::lock_guard<std::mutex> lock(g_rec.mu);
    if (g_rec.written) return;
    g_rec.written = true;
    FlushText();
    std::string path = Cfg().baseDir + "autohost-recorded.toml";
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) {
        DT_ERROR("autohost record: can't write %s", path.c_str());
        return;
    }
    RECT rc{};
    GetClientRect(g_rec.window, &rc);
    std::fprintf(f, "# Recorded by dtserver %s in a %ldx%ld window. Paste into [autohost], set enabled = true\n"
                    "# and record = false, and restart. Waits round the pauses up to 250 ms; trim long ones.\n",
                 kShimVersion, rc.right - rc.left, rc.bottom - rc.top);
    std::fprintf(f, "steps = [\n");
    for (const auto& s : g_rec.steps) {
        std::string esc;
        for (char ch : s) {
            if (ch == '"' || ch == '\\') esc.push_back('\\');
            esc.push_back(ch);
        }
        std::fprintf(f, "  \"%s\",\n", esc.c_str());
    }
    std::fprintf(f, "]\n");
    std::fclose(f);
    DT_INFO("autohost record: the game is hosting; %zu step(s) written to %s", g_rec.steps.size(), path.c_str());
}

void RecordTick() {
    if (NetIsHosting()) {
        if (g_rec.hook) WriteRecording();
        g_note = g_rec.written ? "recorded: autohost-recorded.toml is written" : "recording; the game is hosting";
        return;
    }
    if (g_rec.hook) {
        std::lock_guard<std::mutex> lock(g_rec.mu);
        g_note = "recording: " + std::to_string(g_rec.steps.size()) + " step(s) so far; host by hand";
        return;
    }
    HWND w = FindGameWindow();
    if (!w) {
        g_note = "recording: waiting for the game window";
        return;
    }
    DWORD tid = GetWindowThreadProcessId(w, nullptr);
    g_rec.window = w;
    g_rec.hook = SetWindowsHookExW(WH_GETMESSAGE, RecordProc, nullptr, tid);
    if (!g_rec.hook) {
        g_note = "recording failed: SetWindowsHookEx error " + std::to_string(GetLastError());
        DT_ERROR("autohost record: %s", g_note.c_str());
        g_state = State::Off;
        return;
    }
    DT_INFO("autohost record: watching the game window; host by hand and each click and key is logged as a step");
}

}  // namespace

void AutohostTick() {
    const auto& c = Cfg();
    if (g_state == State::Off) return;
    if (c.autohostRecord) {
        RecordTick();
        return;
    }
    if (DirectHostEnabled()) {
        g_state = State::Off;
        g_note = "off: [host] opens the site at start-up";
        return;
    }
    if (!c.autohost || c.autohostSteps.empty()) {
        g_state = State::Off;
        g_note = c.autohost ? "enabled, but [autohost] steps is empty" : "off";
        return;
    }
    double now = NowS();
    if (NetIsHosting()) {
        if (g_state != State::Done) DT_INFO("autohost: the game is hosting");
        g_state = State::Done;
        g_note = "hosting";
        return;
    }
    switch (g_state) {
        case State::Done:  // hosting stopped: start over after the delay
            g_state = State::Waiting;
            g_next = now + c.autohostDelayS;
            g_note = "the session closed; reopening";
            return;
        case State::Failed:
            if (c.autohostRetryS > 0 && now - g_failedAt >= c.autohostRetryS) {
                g_state = State::Waiting;
                g_next = now;
            }
            return;
        case State::Waiting:
            if (g_next == 0) g_next = now + c.autohostDelayS;
            g_note = "waiting to start";
            if (now < g_next) return;
            g_state = State::Running;
            g_step = 0;
            DT_INFO("autohost: playing %zu step(s) into the game window", c.autohostSteps.size());
            [[fallthrough]];
        case State::Running: {
            if (now < g_next) return;
            if (g_step >= c.autohostSteps.size()) {
                g_state = State::Failed;
                g_failedAt = now;
                g_note = "the script ended and the game is not hosting; fix [autohost] steps";
                DT_ERROR("autohost: %s", g_note.c_str());
                return;
            }
            HWND w = FindGameWindow();
            if (!w) {
                g_next = now + 1;
                return;
            }
            const std::string& step = c.autohostSteps[g_step++];
            g_note = "step " + std::to_string(g_step) + ": " + step;
            g_next = now + RunStep(w, step) / 1000.0;
            return;
        }
        case State::Off: return;
    }
}

std::string AutohostState() { return g_note.empty() ? "idle" : g_note; }

}  // namespace dt::srv
