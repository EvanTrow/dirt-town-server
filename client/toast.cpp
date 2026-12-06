#include "toast.h"

#include <windows.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <thread>

namespace dt::client {

namespace {

constexpr UINT WM_DT_UPDATE = WM_APP + 1;
constexpr COLORREF kKey = RGB(255, 0, 255);
constexpr int kWidth = 720;
constexpr int kLine = 34;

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

void Layout() {
    std::size_t n;
    {
        std::lock_guard lk(g_mu);
        ULONGLONG now = GetTickCount64();
        while (!g_items.empty() && g_items.front().until <= now) g_items.pop_front();
        n = g_items.size();
    }
    if (n == 0) {
        ShowWindow(g_wnd, SW_HIDE);
        return;
    }
    RECT gr{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (HWND game = GameWindow()) {
        GetClientRect(game, &gr);
        MapWindowPoints(game, nullptr, reinterpret_cast<POINT*>(&gr), 2);
    }
    int h = int(n) * kLine + 16;
    int x = gr.left + ((gr.right - gr.left) - kWidth) / 2;
    int y = gr.top + 60;
    SetWindowPos(g_wnd, HWND_TOPMOST, x, y, kWidth, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_wnd, nullptr, TRUE);
}

LRESULT CALLBACK Proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(w, &ps);
            RECT rc;
            GetClientRect(w, &rc);
            HBRUSH key = CreateSolidBrush(kKey);
            FillRect(dc, &rc, key);
            DeleteObject(key);
            HBRUSH bg = CreateSolidBrush(RGB(24, 22, 18));
            HPEN pen = CreatePen(PS_SOLID, 2, RGB(214, 160, 72));
            SelectObject(dc, bg);
            SelectObject(dc, pen);
            RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, 14, 14);
            DeleteObject(bg);
            DeleteObject(pen);
            HFONT font = CreateFontW(22, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                                     L"Segoe UI");
            SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(240, 232, 214));
            std::lock_guard lk(g_mu);
            int y = 8;
            for (auto& it : g_items) {
                RECT line{12, y, rc.right - 12, y + kLine};
                DrawTextW(dc, it.text.c_str(), -1, &line, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                y += kLine;
            }
            DeleteObject(font);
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
                            wc.lpszClassName, L"", WS_POPUP, 0, 0, kWidth, kLine, nullptr, nullptr, wc.hInstance,
                            nullptr);
    SetLayeredWindowAttributes(g_wnd, kKey, 230, LWA_COLORKEY | LWA_ALPHA);
    SetTimer(g_wnd, 1, 500, nullptr);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    DestroyWindow(g_wnd);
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
        while (g_items.size() > 5) g_items.pop_front();
    }
    if (g_wnd) PostMessageW(g_wnd, WM_DT_UPDATE, 0, 0);
}

}  // namespace dt::client
