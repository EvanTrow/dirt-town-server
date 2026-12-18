#include "toast.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "look.h"

namespace dt::client {

namespace {

constexpr UINT WM_DT_UPDATE = WM_APP + 1;
constexpr COLORREF kKey = RGB(255, 0, 255);  // the gaps between notes, shown through

struct Item {
    std::wstring text;
    ULONGLONG until;
};

std::mutex g_mu;
std::deque<Item> g_items;
std::thread g_thread;
std::atomic<DWORD> g_threadId{0};
std::atomic<bool> g_enabled{false};
HWND g_wnd = nullptr;
HFONT g_font = nullptr;  // the toast thread only
bool g_visible = false;
int g_lastX = 0, g_lastY = 0, g_lastW = 0, g_lastH = 0;
std::vector<std::wstring> g_lastTexts;

std::wstring Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring w(std::size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return w;
}

HWND GameWindow() {
    struct Ctx {
        DWORD pid;
        HWND found;
    } ctx{GetCurrentProcessId(), nullptr};
    EnumWindows(
        [](HWND w, LPARAM p) -> BOOL {
            auto c = reinterpret_cast<Ctx*>(p);
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid == c->pid && w != g_wnd && IsWindowVisible(w) && !GetWindow(w, GW_OWNER)) {
                c->found = w;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

double g_scale = 1.0;

int S(double v) { return int(v * g_scale + 0.5); }

// Each toast is one of the game's message notes ("Excavator: done"): a slip of ticket paper with
// the text in bold ink over an ink underline. The notes stack down from the top of the game's
// view, each as wide as its text.
constexpr int kNoteH = 46, kGap = 8, kPadX = 16;

int NoteWidth(HDC dc, const std::wstring& text) {
    SIZE sz{};
    GetTextExtentPoint32W(dc, text.c_str(), int(text.size()), &sz);
    return sz.cx + 2 * S(kPadX);
}

void HideToast() {
    if (g_visible) {
        ShowWindow(g_wnd, SW_HIDE);
        g_visible = false;
    }
}

void Layout() {
    std::vector<std::wstring> texts;
    {
        std::lock_guard lk(g_mu);
        ULONGLONG now = GetTickCount64();
        while (!g_items.empty() && g_items.front().until <= now) g_items.pop_front();
        for (auto& it : g_items) texts.push_back(it.text);
    }
    if (texts.empty()) {
        g_lastTexts.clear();
        HideToast();
        return;
    }
    HWND game = GameWindow();
    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    if (!game || IsIconic(game) || fgPid != GetCurrentProcessId()) {
        HideToast();
        return;
    }
    RECT gr{};
    GetClientRect(game, &gr);
    MapWindowPoints(game, nullptr, reinterpret_cast<POINT*>(&gr), 2);
    int gw = gr.right - gr.left, gh = gr.bottom - gr.top;
    if (gw <= 0 || gh <= 0) {
        HideToast();
        return;
    }
    double s = std::clamp(gh / 1080.0, 0.75, 3.0);
    bool scaleChanged = false;
    if (std::abs(s - g_scale) > 0.01) {
        g_scale = s;
        if (g_font) DeleteObject(g_font);
        g_font = nullptr;
        scaleChanged = true;
    }
    if (!g_font) g_font = look::MakeFont(look::Face::Head, S(19));
    int w = S(260);
    HDC dc = GetDC(g_wnd);
    HGDIOBJ old = SelectObject(dc, g_font);
    for (auto& t : texts) w = std::max(w, NoteWidth(dc, t));
    SelectObject(dc, old);
    ReleaseDC(g_wnd, dc);
    w = std::min(w, gw * 9 / 10);
    int h = int(texts.size()) * (S(kNoteH) + S(kGap)) - S(kGap);
    int x = gr.left + (gw - w) / 2;
    int y = gr.top + S(60);

    bool movedOrResized = !g_visible || x != g_lastX || y != g_lastY || w != g_lastW || h != g_lastH;
    bool contentChanged = scaleChanged || w != g_lastW || h != g_lastH || texts != g_lastTexts;
    if (contentChanged) g_lastTexts = texts;
    if (movedOrResized) {
        UINT flags = SWP_NOACTIVATE | (g_visible ? 0 : SWP_SHOWWINDOW);
        SetWindowPos(g_wnd, HWND_TOPMOST, x, y, w, h, flags);
        g_lastX = x;
        g_lastY = y;
        g_lastW = w;
        g_lastH = h;
        g_visible = true;
    }
    if (contentChanged) InvalidateRect(g_wnd, nullptr, FALSE);
}

LRESULT CALLBACK Proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(w, &ps);
            RECT rc{};
            GetClientRect(w, &rc);
            if (rc.right > 0 && rc.bottom > 0) {
                HDC mem = CreateCompatibleDC(dc);
                HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
                HGDIOBJ oldBmp = SelectObject(mem, bmp);
                look::Fill(mem, rc, kKey);
                if (!g_font) g_font = look::MakeFont(look::Face::Head, S(19));
                HGDIOBJ oldFont = SelectObject(mem, g_font);
                SetBkMode(mem, TRANSPARENT);
                SetTextColor(mem, look::kInk);
                int y = 0;
                for (auto& txt : g_lastTexts) {
                    int nw = std::min<int>(rc.right, NoteWidth(mem, txt));
                    int x = (rc.right - nw) / 2;
                    RECT note{x, y, x + nw, y + S(kNoteH)};
                    look::Paper(mem, note, look::kTicketTop, look::kTicketBottom, look::kTicketRule, std::max(5, S(10)));
                    RECT text{note.left + S(kPadX), note.top + S(4), note.right - S(kPadX), note.top + S(32)};
                    DrawTextW(mem, txt.c_str(), -1, &text, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                    look::Fill(mem, RECT{text.left, note.top + S(34), text.right, note.top + S(34) + std::max(2, S(2.4))},
                               look::kInk);
                    y += S(kNoteH) + S(kGap);
                }
                SelectObject(mem, oldFont);
                BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
                SelectObject(mem, oldBmp);
                DeleteObject(bmp);
                DeleteDC(mem);
            }
            EndPaint(w, &ps);
            return 0;
        }
        case WM_TIMER:
        case WM_DT_UPDATE: Layout(); return 0;
        case WM_NCHITTEST: return HTTRANSPARENT;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

void Thread() {
    g_threadId = GetCurrentThreadId();
    WNDCLASSW wc{};
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"dtclient_toast";
    RegisterClassW(&wc);
    g_wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            wc.lpszClassName, L"", WS_POPUP, 0, 0, 260, 46, nullptr, nullptr, wc.hInstance,
                            nullptr);
    SetLayeredWindowAttributes(g_wnd, kKey, 245, LWA_COLORKEY | LWA_ALPHA);
    SetTimer(g_wnd, 1, 250, nullptr);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    DestroyWindow(g_wnd);
    if (g_font) DeleteObject(g_font);
    g_font = nullptr;
}

}  // namespace

void ToastStart() {
    if (g_enabled.exchange(true)) return;
    g_thread = std::thread(Thread);
}

void ToastStop() {
    if (!g_enabled.exchange(false)) return;
    if (DWORD id = g_threadId) PostThreadMessageW(id, WM_QUIT, 0, 0);
    if (g_thread.joinable()) g_thread.join();
}

void Toast(const std::string& text, double seconds) {
    if (!g_enabled) return;
    {
        std::lock_guard lk(g_mu);
        g_items.push_back({Widen(text), GetTickCount64() + ULONGLONG(seconds * 1000)});
        while (g_items.size() > 3) g_items.pop_front();
    }
    if (g_wnd) PostMessageW(g_wnd, WM_DT_UPDATE, 0, 0);
}

}  // namespace dt::client
