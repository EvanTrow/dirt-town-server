#include "chat.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "../common/log.h"
#include "look.h"

namespace dt::client {
namespace {

using Clock = std::chrono::steady_clock;

struct ChatLine {
    std::wstring sender;
    std::wstring text;
    bool isServer = false;
    Clock::time_point at;
};

constexpr COLORREF kKey = RGB(255, 0, 255);
constexpr int kMaxHistory = 30;
constexpr int kFeedLines = 6;
constexpr int kOpenLines = 12;
constexpr double kFeedTimeoutS = 12.0;
constexpr int kLineH = 22;
constexpr int kInputH = 28;
constexpr int kPad = 10;
constexpr int kPanelW = 460;
constexpr UINT_PTR kTickTimer = 1;
constexpr UINT kMsgWake = WM_APP + 21;

ChatConfig g_cfg;
std::function<void(const std::string&)> g_onSend;
std::mutex g_mu;
std::deque<ChatLine> g_lines;
std::atomic<bool> g_connected{false};
std::atomic<bool> g_running{false};
std::atomic<DWORD> g_threadId{0};
std::thread g_thread;

HWND g_wnd = nullptr;
HWND g_edit = nullptr;
WNDPROC g_origEditProc = nullptr;
HFONT g_fontBody = nullptr;
HFONT g_fontBold = nullptr;
HFONT g_fontInput = nullptr;
HBRUSH g_editBrush = nullptr;
double g_scale = 1.0;
bool g_inputOpen = false;
bool g_visible = false;
bool g_keyWasDown = false;
int g_lastX = 0, g_lastY = 0, g_lastW = 0, g_lastH = 0;

int S(double px) { return std::max(1, int(px * g_scale + 0.5)); }

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

HWND GameWindow() {
    struct Find {
        DWORD pid;
        HWND best = nullptr;
        LONG area = 0;
    } f{GetCurrentProcessId()};
    EnumWindows(
        [](HWND w, LPARAM lp) -> BOOL {
            auto* f = reinterpret_cast<Find*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid != f->pid || !IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
            if (w == g_wnd) return TRUE;
            wchar_t cls[64] = {};
            GetClassNameW(w, cls, 64);
            if (wcscmp(cls, L"DtClientChat") == 0 || wcscmp(cls, L"DtClientToast") == 0 ||
                wcscmp(cls, L"DtClientBrowser") == 0)
                return TRUE;
            RECT r{};
            GetClientRect(w, &r);
            LONG a = (r.right - r.left) * (r.bottom - r.top);
            if (a > f->area) {
                f->area = a;
                f->best = w;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&f));
    return f.best;
}

void RebuildFonts() {
    if (g_fontBody) DeleteObject(g_fontBody);
    if (g_fontBold) DeleteObject(g_fontBold);
    if (g_fontInput) DeleteObject(g_fontInput);
    g_fontBody = look::MakeFont(look::Face::Body, S(16));
    g_fontBold = look::MakeFont(look::Face::Head, S(16));
    g_fontInput = look::MakeFont(look::Face::Type, S(16));
    if (g_edit) SendMessageW(g_edit, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontInput), TRUE);
}

void HideOverlay() {
    if (g_visible && g_wnd) {
        ShowWindow(g_wnd, SW_HIDE);
        g_visible = false;
    }
}

void CloseInput(bool returnFocusToGame) {
    if (!g_inputOpen) return;
    g_inputOpen = false;
    if (g_edit) {
        SetWindowTextW(g_edit, L"");
        ShowWindow(g_edit, SW_HIDE);
    }
    if (g_wnd) {
        LONG_PTR ex = GetWindowLongPtrW(g_wnd, GWL_EXSTYLE);
        ex |= WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
        SetWindowLongPtrW(g_wnd, GWL_EXSTYLE, ex);
        SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        InvalidateRect(g_wnd, nullptr, FALSE);
    }
    if (returnFocusToGame) {
        if (HWND game = GameWindow()) SetForegroundWindow(game);
    }
}

void SubmitInput() {
    if (!g_edit) return;
    wchar_t buf[300] = {};
    int len = GetWindowTextW(g_edit, buf, 299);
    std::string text = len > 0 ? Narrow(std::wstring(buf, len)) : std::string();
    CloseInput(true);
    std::size_t a = text.find_first_not_of(" \t\r\n");
    if (a != std::string::npos) {
        std::size_t b = text.find_last_not_of(" \t\r\n");
        text = text.substr(a, b - a + 1);
        if (!text.empty() && g_onSend) g_onSend(text);
    }
}

LRESULT CALLBACK EditSubclassProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN) {
        if (wp == VK_RETURN) {
            SubmitInput();
            return 0;
        }
        if (wp == VK_ESCAPE) {
            CloseInput(true);
            return 0;
        }
    } else if (msg == WM_CHAR) {
        if (wp == VK_RETURN || wp == VK_ESCAPE) return 0;  // suppress beep
    }
    return CallWindowProcW(g_origEditProc, w, msg, wp, lp);
}

void OpenInput() {
    if (g_inputOpen || !g_wnd || !g_edit) return;
    g_inputOpen = true;
    LONG_PTR ex = GetWindowLongPtrW(g_wnd, GWL_EXSTYLE);
    ex &= ~(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
    SetWindowLongPtrW(g_wnd, GWL_EXSTYLE, ex);
    SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    g_visible = true;
    ShowWindow(g_edit, SW_SHOW);
    SetWindowTextW(g_edit, L"");
    SetForegroundWindow(g_wnd);
    SetFocus(g_edit);
    InvalidateRect(g_wnd, nullptr, FALSE);
}

std::vector<ChatLine> VisibleLines() {
    std::lock_guard lk(g_mu);
    auto now = Clock::now();
    std::vector<ChatLine> out;
    int cap = g_inputOpen ? kOpenLines : kFeedLines;
    for (auto it = g_lines.rbegin(); it != g_lines.rend() && int(out.size()) < cap; ++it) {
        if (!g_inputOpen) {
            double age = std::chrono::duration<double>(now - it->at).count();
            if (age > kFeedTimeoutS) continue;
        }
        out.push_back(*it);
    }
    std::reverse(out.begin(), out.end());
    return out;
}

void UpdateLayout() {
    if (!g_wnd) return;
    HWND game = GameWindow();
    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    bool ourAppActive = game && !IsIconic(game) && fgPid == GetCurrentProcessId();
    if (!ourAppActive || !g_connected.load()) {
        if (g_inputOpen) CloseInput(false);
        HideOverlay();
        return;
    }

    auto lines = VisibleLines();
    if (!g_inputOpen && lines.empty()) {
        HideOverlay();
        return;
    }

    RECT gr{};
    GetClientRect(game, &gr);
    MapWindowPoints(game, nullptr, reinterpret_cast<POINT*>(&gr), 2);
    int gw = gr.right - gr.left, gh = gr.bottom - gr.top;
    if (gw <= 0 || gh <= 0) {
        HideOverlay();
        return;
    }

    double s = std::clamp(gh / 1080.0, 0.75, 2.5);
    if (std::abs(s - g_scale) > 0.01 || !g_fontBody) {
        g_scale = s;
        RebuildFonts();
    }

    int w = std::min(S(kPanelW), gw - S(32));
    int numLines = std::max(int(lines.size()), g_inputOpen ? 1 : 0);
    int h = S(kPad) * 2 + numLines * S(kLineH) + (g_inputOpen ? S(kInputH) + S(8) : 0);
    int x = gr.left + S(18);
    int y = gr.bottom - h - S(280);

    bool moved = !g_visible || x != g_lastX || y != g_lastY || w != g_lastW || h != g_lastH;
    if (moved) {
        UINT flags = g_inputOpen ? SWP_SHOWWINDOW : (SWP_NOACTIVATE | (g_visible ? 0 : SWP_SHOWWINDOW));
        SetWindowPos(g_wnd, HWND_TOPMOST, x, y, w, h, flags);
        g_lastX = x;
        g_lastY = y;
        g_lastW = w;
        g_lastH = h;
        g_visible = true;
    }
    if (g_edit && g_inputOpen) {
        int ex = S(kPad);
        int ey = h - S(kPad) - S(kInputH);
        int ew = w - S(kPad) * 2;
        MoveWindow(g_edit, ex, ey, ew, S(kInputH), TRUE);
    }
    InvalidateRect(g_wnd, nullptr, FALSE);
}

void CheckHotkey() {
    if (!g_cfg.enabled || !g_cfg.key || !g_connected.load()) {
        g_keyWasDown = false;
        return;
    }
    bool down = (GetAsyncKeyState(int(g_cfg.key)) & 0x8000) != 0;
    bool edge = down && !g_keyWasDown;
    g_keyWasDown = down;
    if (!edge || g_inputOpen) return;
    // Ignore if Ctrl/Alt is held (avoid colliding with shortcuts).
    if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) || (GetAsyncKeyState(VK_MENU) & 0x8000)) return;
    HWND game = GameWindow();
    if (!game || GetForegroundWindow() != game) return;
    OpenInput();
    UpdateLayout();
}

LRESULT CALLBACK ChatProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_TIMER:
            if (wp == kTickTimer) {
                CheckHotkey();
                UpdateLayout();
            }
            return 0;
        case kMsgWake:
            UpdateLayout();
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE && g_inputOpen) CloseInput(false);
            return 0;
        case WM_CTLCOLOREDIT: {
            HDC dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, look::kInk);
            SetBkColor(dc, look::kPaperField);
            return reinterpret_cast<LRESULT>(g_editBrush);
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(w, &ps);
            RECT rc{};
            GetClientRect(w, &rc);
            if (rc.right > 0 && rc.bottom > 0) {
                HDC mem = CreateCompatibleDC(dc);
                HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
                HGDIOBJ oldBmp = SelectObject(mem, bmp);

                if (g_inputOpen) {
                    look::Paper(mem, rc, look::kPaperTop, look::kPaperBottom, look::kPaperRule, std::max(6, S(12)));
                    HPEN pen = CreatePen(PS_SOLID, std::max(1, S(2)), look::kInk);
                    HGDIOBJ oldPen = SelectObject(mem, pen);
                    HGDIOBJ oldBr = SelectObject(mem, GetStockObject(NULL_BRUSH));
                    Rectangle(mem, rc.left, rc.top, rc.right, rc.bottom);
                    SelectObject(mem, oldBr);
                    SelectObject(mem, oldPen);
                    DeleteObject(pen);
                } else {
                    look::Paper(mem, rc, look::kTicketTop, look::kTicketBottom, look::kTicketRule, std::max(6, S(12)));
                }

                SetBkMode(mem, TRANSPARENT);
                auto lines = VisibleLines();
                int y = S(kPad);
                if (lines.empty() && g_inputOpen) {
                    HGDIOBJ oldF = SelectObject(mem, g_fontBody);
                    SetTextColor(mem, look::kMuted);
                    RECT r{S(kPad), y, rc.right - S(kPad), y + S(kLineH)};
                    DrawTextW(mem, L"Type a message and press Enter (Esc to cancel)...", -1, &r,
                              DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                    SelectObject(mem, oldF);
                } else {
                    for (const auto& ln : lines) {
                        std::wstring prefix = ln.isServer ? (L"[" + ln.sender + L"] ") : (ln.sender + L": ");
                        HGDIOBJ oldF = SelectObject(mem, g_fontBold);
                        SIZE psz{};
                        GetTextExtentPoint32W(mem, prefix.c_str(), int(prefix.size()), &psz);
                        SetTextColor(mem, ln.isServer ? look::kRed : look::kOchre);
                        RECT pr{S(kPad), y, std::min(rc.right - S(kPad), S(kPad) + psz.cx + S(2)), y + S(kLineH)};
                        DrawTextW(mem, prefix.c_str(), -1, &pr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

                        SelectObject(mem, g_fontBody);
                        SetTextColor(mem, look::kInk);
                        RECT tr{pr.right, y, rc.right - S(kPad), y + S(kLineH)};
                        DrawTextW(mem, ln.text.c_str(), -1, &tr,
                                  DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                        SelectObject(mem, oldF);
                        y += S(kLineH);
                    }
                }

                BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
                SelectObject(mem, oldBmp);
                DeleteObject(bmp);
                DeleteDC(mem);
            }
            EndPaint(w, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_DESTROY:
            KillTimer(w, kTickTimer);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

void ThreadMain() {
    look::LoadFonts();
    g_editBrush = CreateSolidBrush(look::kPaperField);
    WNDCLASSW wc{};
    wc.lpfnWndProc = ChatProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DtClientChat";
    RegisterClassW(&wc);

    g_wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                            wc.lpszClassName, L"", WS_POPUP, 0, 0, 100, 40, nullptr, nullptr, wc.hInstance, nullptr);
    SetLayeredWindowAttributes(g_wnd, kKey, 238, LWA_ALPHA | LWA_COLORKEY);

    g_edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                             WS_CHILD | ES_AUTOHSCROLL, 10, 10, 200, 24, g_wnd, nullptr, wc.hInstance, nullptr);
    SendMessageW(g_edit, EM_SETLIMITTEXT, 240, 0);
    g_origEditProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(g_edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(EditSubclassProc)));

    RebuildFonts();
    SetTimer(g_wnd, kTickTimer, 50, nullptr);
    g_threadId = GetCurrentThreadId();

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    if (g_fontBody) DeleteObject(g_fontBody);
    if (g_fontBold) DeleteObject(g_fontBold);
    if (g_fontInput) DeleteObject(g_fontInput);
    if (g_editBrush) DeleteObject(g_editBrush);
    g_fontBody = g_fontBold = g_fontInput = nullptr;
    g_editBrush = nullptr;
    g_wnd = g_edit = nullptr;
}

}  // namespace

void ChatStart(const ChatConfig& cfg, std::function<void(const std::string&)> onSend) {
    if (g_running.exchange(true)) return;
    g_cfg = cfg;
    g_onSend = std::move(onSend);
    if (!g_cfg.enabled) {
        DT_INFO("chat: disabled in dtclient.toml");
        return;
    }
    DT_INFO("chat: ready (press %s while connected to chat)", g_cfg.keyName.c_str());
    g_thread = std::thread(ThreadMain);
}

void ChatStop() {
    if (!g_running.exchange(false)) return;
    if (HWND w = g_wnd) PostMessageW(w, WM_CLOSE, 0, 0);
    if (g_thread.joinable()) g_thread.join();
}

void ChatSetConnected(bool connected) {
    g_connected.store(connected);
    if (HWND w = g_wnd) PostMessageW(w, kMsgWake, 0, 0);
}

void ChatPush(const std::string& sender, const std::string& text, bool isServer) {
    if (!g_cfg.enabled || text.empty()) return;
    {
        std::lock_guard lk(g_mu);
        g_lines.push_back({Widen(sender), Widen(text), isServer, Clock::now()});
        while (g_lines.size() > kMaxHistory) g_lines.pop_front();
    }
    if (HWND w = g_wnd) PostMessageW(w, kMsgWake, 0, 0);
}

}  // namespace dt::client
