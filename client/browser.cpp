#include "browser.h"

#include <winsock2.h>
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

// GDI+ draws the anti-aliased marks (the pencil circle, the cross, the dots, the clip); its headers
// want min and max, which NOMINMAX takes away.
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <objidl.h>
#include <gdiplus.h>

#include "../common/log.h"
#include "../common/version.h"
#include "look.h"
#include "serverlist.h"
#include "toast.h"

namespace dt::client {

namespace {

// ---- messages, ids, palette ----
constexpr UINT WM_DT_REFRESHED = WM_APP + 10;
constexpr UINT WM_DT_ADDED = WM_APP + 11;
constexpr UINT WM_DT_TOGGLE = WM_APP + 13;
constexpr UINT_PTR kTimerPoll = 1;    // key hook, join watch, position: every 50 ms
constexpr UINT_PTR kTimerRefresh = 2; // while open: every 10 s

enum Id : int {
    kNone = 0,
    kClose,
    kAdd,
    kRemove,
    kRefresh,
    kCopy,
    kJoin,
    kEdit,
    kRow0 = 1000,
};

using namespace look;

// Logical size of the panel; everything is multiplied by the scale. The panel is a sheet of the
// game's clipboard paper: the clip stands above the sheet's top edge, and the board shows below
// and to the right of it.
constexpr int kW = 920, kH = 600;
constexpr int kTop = 18;                                 // the sheet's top edge; the clip is above
constexpr int kEdge = 6;                                 // the board under the sheet
constexpr int kPaperR = kW - kEdge, kPaperB = kH - kEdge;
constexpr int kPad = 32, kRight = kPaperR - kPad;        // content edges
constexpr int kClipW = 180, kClipH = 36;
constexpr int kRowH = 52;
// Columns.
constexpr int kNameX = kPad + 26, kSiteX = 500, kSiteW = 190, kPlayersX = 700, kPlayersW = 86, kPingX = 796;
// The add row.
constexpr int kAddY = kPaperB - 114, kAddH = 42, kFieldW = 300;

enum class MsgKind { Info, Good, Warn, Bad };

// ---- shared state ----
BrowserConfig g_cfg;
std::thread g_thread;
std::atomic<DWORD> g_threadId{0};
HWND g_wnd = nullptr, g_edit = nullptr;
WNDPROC g_editProc = nullptr;

std::mutex g_mu;                   // guards g_list
std::vector<ServerEntry> g_list;
std::atomic<bool> g_refreshing{false};

std::atomic<bool> g_joinHook{false};
std::atomic<std::uint64_t> g_pendingJoin{0};
std::atomic<ULONGLONG> g_pendingSince{0};
std::atomic<std::uint64_t> g_watchId{0};  // a join handed to the game, waiting for its dial
std::atomic<ULONGLONG> g_takenAt{0};
std::atomic<int> g_connected{0};

// UI thread only
int g_sel = -1, g_scroll = 0, g_hover = kNone;
std::string g_msg;
MsgKind g_msgKind = MsgKind::Info;
std::string g_watchName;
double g_scale = 1.0;
bool g_keyDown = false;
ULONGLONG g_gameSeenAt = 0;
bool g_hinted = false;

struct Hit {
    RECT r;
    int id;
};
std::vector<Hit> g_hits;

struct Fonts {
    HFONT title = nullptr, name = nullptr, body = nullptr, caption = nullptr, button = nullptr, type = nullptr,
          typeSmall = nullptr, edit = nullptr;
    double scale = 0;
} g_fonts;

ULONG_PTR g_gdiplus = 0;

// ---- helpers ----
std::wstring W(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring w(std::size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return w;
}

std::string U(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(std::size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

int S(double v) { return int(std::lround(v * g_scale)); }

bool IsOurWindowClass(HWND w) {
    wchar_t cls[64] = {};
    GetClassNameW(w, cls, 64);
    return std::wcsncmp(cls, L"dtclient_", 9) == 0;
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
            if (pid == c->pid && IsWindowVisible(w) && !GetWindow(w, GW_OWNER) && !IsOurWindowClass(w)) {
                c->found = w;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

bool ForegroundIsOurs() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

void ShowToast(const std::string& text, double seconds = 8.0) {
    if (!g_cfg.toasts) return;
    ToastStart();
    dt::client::Toast(text, seconds);
}

void SetMsg(const std::string& text, MsgKind kind = MsgKind::Info) {
    g_msg = text;
    g_msgKind = kind;
    if (g_wnd) InvalidateRect(g_wnd, nullptr, FALSE);
}

std::string DisplayName(const ServerEntry& s) {
    if (!s.name.empty()) return s.name;
    if (!s.label.empty()) return s.label;
    return s.address;
}

// ---- background work ----
void StartRefresh() {
    if (g_refreshing.exchange(true)) return;
    std::vector<ServerEntry> work;
    {
        std::lock_guard lk(g_mu);
        work = g_list;
    }
    if (g_wnd) InvalidateRect(g_wnd, nullptr, FALSE);
    std::thread([work = std::move(work)]() mutable {
        QueryServers(work);
        {
            std::lock_guard lk(g_mu);
            for (auto& r : work)
                for (auto& s : g_list)
                    if (s.address == r.address && s.infoPort == r.infoPort) {
                        std::string label = s.label;
                        s = r;
                        s.label = label;
                    }
        }
        g_refreshing = false;
        if (g_wnd) PostMessageW(g_wnd, WM_DT_REFRESHED, 0, 0);
    }).detach();
}

struct AddResult {
    std::string address;
    std::optional<Endpoint> ep;
};

void StartAdd(const std::string& text) {
    SetMsg("Looking up " + text + "...");
    std::thread([text] {
        auto res = std::make_unique<AddResult>();
        res->address = text;
        res->ep = ResolveAddress(text);
        if (g_wnd && PostMessageW(g_wnd, WM_DT_ADDED, 0, reinterpret_cast<LPARAM>(res.get()))) res.release();
    }).detach();
}

void Save() {
    std::vector<ServerEntry> copy;
    {
        std::lock_guard lk(g_mu);
        copy = g_list;
    }
    if (!SaveServers(g_cfg.listPath, copy)) {
        DT_ERROR("browser: cannot write %s", g_cfg.listPath.c_str());
        SetMsg("Could not save the list to " + g_cfg.listPath + ".", MsgKind::Bad);
    }
}

// ---- actions ----
std::optional<ServerEntry> Selected() {
    std::lock_guard lk(g_mu);
    if (g_sel < 0 || std::size_t(g_sel) >= g_list.size()) return std::nullopt;
    return g_list[std::size_t(g_sel)];
}

void HideBrowser();

void CopyText(const std::string& text) {
    if (!OpenClipboard(g_wnd)) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1)) {
        std::memcpy(GlobalLock(h), text.c_str(), text.size() + 1);
        GlobalUnlock(h);
        if (!SetClipboardData(CF_TEXT, h)) GlobalFree(h);
    }
    CloseClipboard();
}

void DoCopy() {
    auto s = Selected();
    if (!s) return SetMsg("Pick a server first.", MsgKind::Warn);
    if (!s->ep) return SetMsg("That address was not found, so it has no server ID.", MsgKind::Bad);
    std::string id = std::to_string(EncodeId(IdKind::Server, *s->ep));
    CopyText(id);
    SetMsg("Copied server ID " + id + ". Paste it in the game's JOIN box, or send it to friends who have dtclient.",
           MsgKind::Good);
}

void DoJoin() {
    auto s = Selected();
    if (!s) return SetMsg("Pick a server first.", MsgKind::Warn);
    if (!s->ep) {
        if (g_refreshing || !s->answered && s->status == "not asked yet")
            return SetMsg("Still looking that server up. Try again in a moment.");
        return SetMsg("That address was not found. Check it, then press Refresh.", MsgKind::Bad);
    }
    if (s->answered && !s->versionOk) {
        if (!s->version.empty() && dt::CompareVersions(s->version, dt::kVersion) > 0)
            return SetMsg("That server needs dtclient " + s->version + "; you have " + dt::kVersion +
                              ". Update the client mod: " + dt::kReleasesUrl,
                          MsgKind::Bad);
        return SetMsg("That server runs an older dtserver (" + (s->version.empty() ? std::string("?") : s->version) +
                          ") and lets in only its own dtclient; you have " + dt::kVersion +
                          ". Ask its owner to update the server.",
                      MsgKind::Bad);
    }
    if (g_connected > 0)
        return SetMsg("You are on a server already. Leave it (Esc, leave game), then join from the main menu.",
                      MsgKind::Warn);
    if (!g_joinHook)
        return SetMsg("This game build does not take join requests from the mod. Use Copy ID, then paste the ID "
                      "in the game's JOIN box.",
                      MsgKind::Warn);
    std::uint64_t id = EncodeId(IdKind::Server, *s->ep);
    ULONGLONG now = GetTickCount64();
    g_watchName = DisplayName(*s);
    g_takenAt = 0;
    g_watchId = id;
    g_pendingSince = now;
    g_pendingJoin = id;
    DT_INFO("browser: join %s (%s), server ID %llu", g_watchName.c_str(), FormatEndpoint(*s->ep).c_str(), id);
    SetMsg("");
    HideBrowser();
    ShowToast("Joining " + g_watchName + "...", 6);
}

void DoRemove() {
    std::string name;
    {
        std::lock_guard lk(g_mu);
        if (g_sel < 0 || std::size_t(g_sel) >= g_list.size()) return SetMsg("Pick a server first.", MsgKind::Warn);
        name = DisplayName(g_list[std::size_t(g_sel)]);
        g_list.erase(g_list.begin() + g_sel);
        if (g_sel >= int(g_list.size())) g_sel = int(g_list.size()) - 1;
    }
    Save();
    SetMsg("Removed " + name + ".");
}

void DoAdd() {
    wchar_t buf[300] = {};
    GetWindowTextW(g_edit, buf, 300);
    std::string text = U(buf);
    while (!text.empty() && text.back() == ' ') text.pop_back();
    while (!text.empty() && text.front() == ' ') text.erase(0, 1);
    if (text.empty()) {
        SetFocus(g_edit);
        return SetMsg("Type the server's address (host:port) or its server ID in the box, then press Add.");
    }
    StartAdd(text);
}

void OnAdded(AddResult* r) {
    if (!r) return;
    std::unique_ptr<AddResult> res(r);
    if (!res->ep) return SetMsg("Cannot find " + res->address + ". Use host:port, for example 203.0.113.10:27015.", MsgKind::Bad);
    // A pasted server ID is stored as the address inside it.
    std::string address = res->address;
    if (res->address.find_first_not_of("0123456789") == std::string::npos) address = FormatEndpoint(*res->ep);
    {
        std::lock_guard lk(g_mu);
        for (std::size_t i = 0; i < g_list.size(); ++i)
            if (g_list[i].ep && *g_list[i].ep == *res->ep) {
                g_sel = int(i);
                SetMsg(DisplayName(g_list[i]) + " is in the list already.");
                return;
            }
        ServerEntry s;
        s.address = address;
        s.ep = res->ep;
        g_list.push_back(s);
        g_sel = int(g_list.size()) - 1;
    }
    SetWindowTextW(g_edit, L"");
    Save();
    SetMsg("Added " + address + ".", MsgKind::Good);
    SetFocus(g_wnd);
    StartRefresh();
}

// ---- layout and painting ----
void MakeFonts() {
    if (g_fonts.scale == g_scale) return;
    for (HFONT f : {g_fonts.title, g_fonts.name, g_fonts.body, g_fonts.caption, g_fonts.button, g_fonts.type,
                    g_fonts.typeSmall, g_fonts.edit})
        if (f) DeleteObject(f);
    g_fonts.title = MakeFont(Face::Head, S(34));
    g_fonts.name = MakeFont(Face::Head, S(19));
    g_fonts.body = MakeFont(Face::Body, S(15));
    g_fonts.caption = MakeFont(Face::Body, S(12));
    g_fonts.button = MakeFont(Face::Head, S(15));
    g_fonts.type = MakeFont(Face::Type, S(16));
    g_fonts.typeSmall = MakeFont(Face::Type, S(14));
    g_fonts.edit = MakeFont(Face::Type, S(17));
    g_fonts.scale = g_scale;
    if (g_edit) SendMessageW(g_edit, WM_SETFONT, WPARAM(g_fonts.edit), TRUE);
}

RECT R(int x, int y, int w, int h) { return RECT{S(x), S(y), S(x + w), S(y + h)}; }

// Row area, in logical units.
constexpr int kListTop = 164;
int ListBottom() { return kPaperB - 160; }
int VisibleRows() { return std::max(1, (ListBottom() - kListTop) / kRowH); }

RECT ClipRect() { return R((kPaperR - kClipW) / 2, 0, kClipW, kClipH); }

void Position() {
    HWND game = GameWindow();
    RECT gr{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    UINT dpi = 96;
    if (game) {
        GetClientRect(game, &gr);
        MapWindowPoints(game, nullptr, reinterpret_cast<POINT*>(&gr), 2);
        using GetDpi_t = UINT(WINAPI*)(HWND);
        static auto getDpi = reinterpret_cast<GetDpi_t>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
        if (getDpi) dpi = getDpi(game);
    }
    int gw = gr.right - gr.left, gh = gr.bottom - gr.top;
    double s = std::max(dpi / 96.0, gh / 1080.0) * g_cfg.scale;
    s = std::clamp(s, 0.75, 4.0);
    // Never larger than the game's view.
    s = std::min(s, std::min(gw * 0.95 / kW, gh * 0.95 / kH));
    if (s < 0.5) s = 0.5;
    if (std::abs(s - g_scale) > 0.01) {
        g_scale = s;
        MakeFonts();
    }
    int w = S(kW), h = S(kH);
    int x = gr.left + (gw - w) / 2, y = gr.top + (gh - h) / 2;
    RECT cur;
    GetWindowRect(g_wnd, &cur);
    static bool placed = false;
    if (!placed || cur.left != x || cur.top != y || cur.right - cur.left != w || cur.bottom - cur.top != h) {
        placed = true;
        SetWindowPos(g_wnd, nullptr, x, y, w, h, SWP_NOACTIVATE | SWP_NOZORDER);
        // The window's shape: the sheet, the board under it, and the clip above it.
        HRGN rgn = CreateRectRgn(0, S(kTop), S(kPaperR), S(kPaperB));
        HRGN board = CreateRectRgn(S(kEdge), S(kTop + kEdge), w, h);
        RECT c = ClipRect();
        HRGN clip = CreateRoundRectRgn(c.left, c.top, c.right + 1, c.bottom + 1, S(12), S(12));
        CombineRgn(rgn, rgn, board, RGN_OR);
        CombineRgn(rgn, rgn, clip, RGN_OR);
        DeleteObject(board);
        DeleteObject(clip);
        SetWindowRgn(g_wnd, rgn, TRUE);
        RECT er = R(kPad + 10, kAddY + 9, kFieldW - 20, kAddH - 18);
        SetWindowPos(g_edit, nullptr, er.left, er.top, er.right - er.left, er.bottom - er.top, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(g_wnd, nullptr, FALSE);
    }
}

// ---- drawing ----
Gdiplus::Color GC(COLORREF c) { return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c)); }

float SF(double v) { return float(v * g_scale); }

void Text(HDC dc, const std::string& s, RECT r, HFONT f, COLORREF c, UINT flags = DT_LEFT, int spacing = 0) {
    SelectObject(dc, f);
    SetTextColor(dc, c);
    SetTextCharacterExtra(dc, spacing);
    std::wstring w = W(s);
    DrawTextW(dc, w.c_str(), int(w.size()), &r, flags | DT_NOPREFIX | DT_END_ELLIPSIS | DT_SINGLELINE | DT_VCENTER);
    SetTextCharacterExtra(dc, 0);
}

int TextWidth(HDC dc, const std::string& s, HFONT f) {
    SelectObject(dc, f);
    std::wstring w = W(s);
    SIZE sz{};
    GetTextExtentPoint32W(dc, w.c_str(), int(w.size()), &sz);
    return sz.cx;
}

std::string Upper(const std::string& s) {
    std::wstring w = W(s);
    if (!w.empty()) CharUpperBuffW(w.data(), DWORD(w.size()));
    return U(w);
}

// Small capitals, spaced out: the game's labels ("SAVED AUTOMATICALLY", "SITE"). DrawText lays
// a line out without the spacing and then draws it with it, which cut the last letter off a
// right-aligned label, so labels go through TextOut, whose own alignment counts the spacing.
void Caps(HDC dc, const std::string& s, RECT r, COLORREF c = kMuted, UINT flags = DT_LEFT) {
    SelectObject(dc, g_fonts.caption);
    SetTextColor(dc, c);
    SetTextCharacterExtra(dc, std::max(1, S(1.2)));
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    bool right = (flags & DT_RIGHT) != 0;
    UINT oldAlign = SetTextAlign(dc, (right ? TA_RIGHT : TA_LEFT) | TA_TOP | TA_NOUPDATECP);
    std::wstring w = W(s);
    TextOutW(dc, right ? r.right : r.left, r.top + (r.bottom - r.top - tm.tmHeight) / 2, w.c_str(), int(w.size()));
    SetTextAlign(dc, oldAlign);
    SetTextCharacterExtra(dc, 0);
}

// A rectangle's outline, `pen` pixels thick inside it, with square corners like the game's.
void Frame(HDC dc, const RECT& r, COLORREF c, int pen) {
    Fill(dc, RECT{r.left, r.top, r.right, r.top + pen}, c);
    Fill(dc, RECT{r.left, r.bottom - pen, r.right, r.bottom}, c);
    Fill(dc, RECT{r.left, r.top, r.left + pen, r.bottom}, c);
    Fill(dc, RECT{r.right - pen, r.top, r.right, r.bottom}, c);
}

int Pen() { return std::max(2, S(2.5)); }

// A dotted leader, like the settings sheet's between a label and its control.
void Leader(HDC dc, int x0, int x1, int y) {
    int step = std::max(3, S(4)), dot = std::max(1, S(1.4));
    for (int x = S(x0); x + dot <= S(x1); x += step) Fill(dc, RECT{x, S(y), x + dot, S(y) + dot}, kFaint);
}

// The red pencil ring the start screen puts round the chosen site: a little more than one turn,
// tilted, not quite round, so its ends pass each other. `seed` keeps each row's ring the same.
void PencilRing(Gdiplus::Graphics* g, const RECT& r, int seed) {
    if (!g) return;
    constexpr int kPoints = 30;
    constexpr double kPi = 3.14159265358979;
    double cx = (r.left + r.right) / 2.0, cy = (r.top + r.bottom) / 2.0;
    double a = (r.right - r.left) / 2.0, b = (r.bottom - r.top) / 2.0;
    double tilt = -0.04 + 0.015 * (seed % 3), phase = 0.9 * seed;
    Gdiplus::PointF pts[kPoints + 1];
    for (int i = 0; i <= kPoints; ++i) {
        double t = double(i) / kPoints;
        double th = 3.75 + t * 2 * kPi * 1.08;
        double k = (0.97 + 0.07 * t) * (1 + 0.025 * std::sin(3 * th + phase));
        double x = a * k * std::cos(th), y = b * k * std::sin(th);
        pts[i] = {float(cx + x * std::cos(tilt) - y * std::sin(tilt)), float(cy + x * std::sin(tilt) + y * std::cos(tilt))};
    }
    Gdiplus::Pen pen(GC(kRed), std::max(1.5f, SF(2.2)));
    pen.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    g->DrawCurve(&pen, pts, kPoints + 1, 0.5f);
}

// The settings sheet's close mark: a red cross.
void Cross(Gdiplus::Graphics* g, const RECT& r, COLORREF c) {
    if (!g) return;
    float in = SF(8);
    Gdiplus::Pen pen(GC(c), std::max(2.f, SF(3.2)));
    pen.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
    float l = r.left + in, t = r.top + in, rr = r.right - in, b = r.bottom - in;
    g->DrawLine(&pen, l, t, rr, b);
    g->DrawLine(&pen, rr, t, l, b);
}

void Dot(Gdiplus::Graphics* g, double cx, double cy, double rad, COLORREF c) {
    if (!g) return;
    Gdiplus::SolidBrush brush(GC(c));
    g->FillEllipse(&brush, float(cx - rad), float(cy - rad), float(2 * rad), float(2 * rad));
}

void RoundFill(Gdiplus::Graphics* g, const RECT& r, float rad, COLORREF c) {
    if (!g) return;
    Gdiplus::GraphicsPath path;
    float l = float(r.left), t = float(r.top), w = float(r.right - r.left), h = float(r.bottom - r.top), d = 2 * rad;
    path.AddArc(l, t, d, d, 180, 90);
    path.AddArc(l + w - d, t, d, d, 270, 90);
    path.AddArc(l + w - d, t + h - d, d, d, 0, 90);
    path.AddArc(l, t + h - d, d, d, 90, 90);
    path.CloseFigure();
    Gdiplus::SolidBrush brush(GC(c));
    g->FillPath(&brush, &path);
}

// The game's buttons: capitals in a heavy ink frame; the main one is filled with ink.
void Button(HDC dc, int id, RECT r, const char* label, bool primary, bool enabled) {
    bool hover = enabled && g_hover == id;
    COLORREF edge = kInk, text = kInk;
    if (!enabled) {
        edge = text = kFaint;
    } else if (primary) {
        Fill(dc, r, hover ? kInkHover : kInk);
        edge = hover ? kInkHover : kInk;
        text = kPaperTop;
    } else if (hover) {
        Fill(dc, r, kShade);
    }
    Frame(dc, r, edge, Pen());
    Text(dc, label, r, g_fonts.button, text, DT_CENTER);
    if (enabled) g_hits.push_back({r, id});
}

void Paint(HDC dc, const RECT& rc) {
    g_hits.clear();
    std::vector<ServerEntry> list;
    {
        std::lock_guard lk(g_mu);
        list = g_list;
    }
    if (g_sel >= int(list.size())) g_sel = int(list.size()) - 1;
    SetBkMode(dc, TRANSPARENT);
    // Without GDI+ (it did not start) the marks are left out and the rest still draws.
    std::optional<Gdiplus::Graphics> gfx;
    if (g_gdiplus) {
        gfx.emplace(dc);
        gfx->SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        gfx->SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    }
    Gdiplus::Graphics* g = gfx ? &*gfx : nullptr;

    // The board, the sheet, and the clip holding it.
    Fill(dc, rc, kBoard);
    RECT sheet = R(0, kTop, kPaperR, kPaperB - kTop);
    Paper(dc, sheet, kPaperTop, kPaperBottom, kPaperRule, std::max(6, S(12)));
    Frame(dc, sheet, kFaint, 1);
    RECT clip = ClipRect();
    RoundFill(g, clip, SF(6), kClipEdge);
    RECT body{clip.left + S(2), clip.top + S(2), clip.right - S(2), clip.bottom - S(4)};
    RoundFill(g, body, SF(5), kClip);
    RECT slot = R((kPaperR - kClipW) / 2 + 22, 10, kClipW - 44, 8);
    RoundFill(g, slot, SF(4), kClipSlot);

    // Header: the title, the count and the close cross over a heavy rule, like the site register.
    Text(dc, "SERVER REGISTER", R(kPad, 44, 460, 44), g_fonts.title, kInk, DT_LEFT, std::max(0, S(0.5)));
    std::string count = std::to_string(list.size()) + (list.size() == 1 ? " SERVER" : " SERVERS");
    Caps(dc, count, R(kRight - 260, 52, 204, 30), kMuted, DT_RIGHT);
    RECT xr = R(kRight - 32, 50, 32, 32);
    if (g_hover == kClose) Frame(dc, xr, kInk, Pen());
    Cross(g, xr, kRed);
    g_hits.push_back({xr, kClose});
    Fill(dc, R(kPad, 92, kRight - kPad, 3), kInk);
    Caps(dc, g_cfg.keyName + " OR ESC TO CLOSE", R(kPad, 100, 400, 20));
    if (g_refreshing) Caps(dc, "ASKING SERVERS...", R(kRight - 300, 100, 300, 20), kMuted, DT_RIGHT);

    // Column heads.
    Caps(dc, "SERVER", R(kNameX, 134, 200, 20));
    Caps(dc, "SITE", R(kSiteX, 134, kSiteW, 20));
    Caps(dc, "PLAYERS", R(kPlayersX, 134, kPlayersW, 20), kMuted, DT_RIGHT);
    Caps(dc, "PING", R(kPingX, 134, kRight - kPingX, 20), kMuted, DT_RIGHT);
    Fill(dc, R(kPad, 158, kRight - kPad, 1), kFaint);

    // Rows.
    int vis = VisibleRows();
    g_scroll = std::clamp(g_scroll, 0, std::max(0, int(list.size()) - vis));
    if (g_sel >= 0) {
        if (g_sel < g_scroll) g_scroll = g_sel;
        if (g_sel >= g_scroll + vis) g_scroll = g_sel - vis + 1;
    }
    RECT listArea = R(kPad - 12, kListTop, kRight - kPad + 24, ListBottom() - kListTop);
    HRGN clipRgn = CreateRectRgnIndirect(&listArea);
    SelectClipRgn(dc, clipRgn);
    if (g) g->SetClip(Gdiplus::Rect(listArea.left, listArea.top, listArea.right - listArea.left, listArea.bottom - listArea.top));
    if (list.empty()) {
        Text(dc, "NO SERVERS YET", R(kPad, kListTop + 40, kRight - kPad, 30), g_fonts.name, kInk, DT_CENTER);
        Text(dc, "Type a server's address (host:port) or its server ID below, then press ADD.",
             R(kPad, kListTop + 74, kRight - kPad, 26), g_fonts.body, kMuted, DT_CENTER);
    }
    constexpr int kNameMax = kSiteX - kNameX - 24;
    for (int i = g_scroll; i < int(list.size()) && i < g_scroll + vis; ++i) {
        auto& s = list[std::size_t(i)];
        int y = kListTop + 4 + (i - g_scroll) * kRowH;
        RECT row = R(kPad - 8, y, kRight - kPad + 16, kRowH - 4);
        bool selected = i == g_sel;
        if (g_hover == kRow0 + i && !selected) Fill(dc, row, kShade);
        g_hits.push_back({row, kRow0 + i});

        COLORREF dot = s.answered ? (!s.versionOk ? kRed : s.hosting ? kGreen : kOchre) : (s.status == "address not found" ? kRed : kFaint);
        Dot(g, S(kPad + 10) + 0.5, S(y + 17) + 0.5, std::max(3.0, 5.0 * g_scale), dot);
        std::string name = Upper(DisplayName(s));
        int nameW = std::min(int(std::lround(TextWidth(dc, name, g_fonts.name) / g_scale)), kNameMax);
        Text(dc, name, R(kNameX, y + 4, kNameMax, 26), g_fonts.name, selected ? kRed : kInk);
        if (kNameX + nameW + 30 < kSiteX - 12) Leader(dc, kNameX + nameW + 30, kSiteX - 12, y + 22);
        if (selected) PencilRing(g, R(kNameX - 9, y - 1, nameW + 30, 35), i);
        std::string second = s.address + "  \xC2\xB7  " + s.status;  // U+00B7
        Text(dc, second, R(kNameX, y + 29, kSiteX - kNameX - 10, 18), g_fonts.typeSmall, kMuted);
        if (s.answered) {
            Text(dc, s.site, R(kSiteX, y + 4, kSiteW, 26), g_fonts.type, kInk);
            Text(dc, std::to_string(s.players) + " / " + std::to_string(s.cap), R(kPlayersX, y + 4, kPlayersW, 26),
                 g_fonts.type, s.players >= s.cap && s.cap > 0 ? kRed : kInk, DT_RIGHT);
            Text(dc, std::to_string(s.pingMs) + " ms", R(kPingX, y + 4, kRight - kPingX, 26), g_fonts.type,
                 s.pingMs > 150 ? kOchre : kInk, DT_RIGHT);
        }
    }
    if (g) g->ResetClip();
    SelectClipRgn(dc, nullptr);
    DeleteObject(clipRgn);
    if (int(list.size()) > vis) {  // scroll bar, at the sheet's edge like the settings sheet's
        int track = ListBottom() - kListTop;
        int th = std::max(24, track * vis / int(list.size()));
        int ty = kListTop + (track - th) * g_scroll / std::max(1, int(list.size()) - vis);
        Fill(dc, R(kPaperR - 14, ty, 6, th), kInk);
    }
    Fill(dc, R(kPad, ListBottom() + 6, kRight - kPad, 1), kFaint);

    // Add box and buttons.
    Caps(dc, "ADD A SERVER: ADDRESS (HOST:PORT) OR SERVER ID", R(kPad, kAddY - 28, 480, 20));
    RECT field = R(kPad, kAddY, kFieldW, kAddH);
    Fill(dc, field, kPaperField);
    Frame(dc, field, GetFocus() == g_edit ? kInk : kMuted, Pen());
    Button(dc, kAdd, R(kPad + kFieldW + 10, kAddY, 86, kAddH), "ADD", false, true);
    bool sel = g_sel >= 0;
    int bx = kRight;
    bx -= 120;
    Button(dc, kJoin, R(bx, kAddY, 120, kAddH), "JOIN", true, sel);
    bx -= 104;
    Button(dc, kCopy, R(bx, kAddY, 96, kAddH), "COPY ID", false, sel);
    bx -= 104;
    Button(dc, kRefresh, R(bx, kAddY, 96, kAddH), "REFRESH", false, !g_refreshing && !list.empty());
    bx -= 104;
    Button(dc, kRemove, R(bx, kAddY, 96, kAddH), "REMOVE", false, sel);

    // Message line.
    std::string msg = g_msg;
    COLORREF mc = g_msgKind == MsgKind::Good ? kGreen : g_msgKind == MsgKind::Warn ? kOchre : g_msgKind == MsgKind::Bad ? kRed : kMuted;
    if (msg.empty()) {
        mc = kMuted;
        msg = "Double-click a server or press JOIN. Join from the main menu; joining from inside a site does not work.";
    }
    SelectObject(dc, g_fonts.body);
    SetTextColor(dc, mc);
    std::wstring wm = W(msg);
    RECT mr = R(kPad, kAddY + kAddH + 14, kRight - kPad, 44);
    DrawTextW(dc, wm.c_str(), int(wm.size()), &mr, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
}

int HitAt(int x, int y) {
    POINT p{x, y};
    for (auto it = g_hits.rbegin(); it != g_hits.rend(); ++it)
        if (PtInRect(&it->r, p)) return it->id;
    return kNone;
}

void Select(int i) {
    std::size_t n;
    {
        std::lock_guard lk(g_mu);
        n = g_list.size();
    }
    if (n == 0) return;
    g_sel = std::clamp(i, 0, int(n) - 1);
    if (!g_msg.empty() && g_msgKind != MsgKind::Bad) g_msg.clear();
    InvalidateRect(g_wnd, nullptr, FALSE);
}

void Action(int id) {
    switch (id) {
        case kClose: HideBrowser(); break;
        case kAdd: DoAdd(); break;
        case kRemove: DoRemove(); break;
        case kRefresh: StartRefresh(); break;
        case kCopy: DoCopy(); break;
        case kJoin: DoJoin(); break;
        default: break;
    }
    if (g_wnd) InvalidateRect(g_wnd, nullptr, FALSE);
}

// ---- show / hide ----
bool Visible() { return g_wnd && IsWindowVisible(g_wnd); }

// Moves the keyboard focus between the game's window and the browser's. The two windows belong
// to different threads, and during play the game holds mouse capture and clips the cursor, so
// the first click on the browser went to the game. Sharing the game thread's input state for
// the switch lets this thread take the focus and release the capture.
void FocusWindow(HWND target, bool releaseMouse) {
    HWND game = GameWindow();
    DWORD me = GetCurrentThreadId();
    DWORD gameTid = game ? GetWindowThreadProcessId(game, nullptr) : 0;
    bool attached = gameTid && gameTid != me && AttachThreadInput(me, gameTid, TRUE);
    if (releaseMouse) {
        ReleaseCapture();
        ClipCursor(nullptr);
    }
    SetForegroundWindow(target);
    SetActiveWindow(target);
    SetFocus(target);
    if (attached) AttachThreadInput(me, gameTid, FALSE);
}

void ShowBrowser() {
    HWND game = GameWindow();
    if (game && GetWindow(g_wnd, GW_OWNER) != game) SetWindowLongPtrW(g_wnd, GWLP_HWNDPARENT, LONG_PTR(game));
    Position();
    ShowWindow(g_wnd, SW_SHOW);
    SetWindowPos(g_wnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    FocusWindow(g_wnd, true);
    StartRefresh();
    SetTimer(g_wnd, kTimerRefresh, 10000, nullptr);
    DT_INFO("browser: opened");
}

void HideBrowser() {
    if (!Visible()) return;
    KillTimer(g_wnd, kTimerRefresh);
    ShowWindow(g_wnd, SW_HIDE);
    if (HWND game = GameWindow()) FocusWindow(game, false);
}

void Toggle() {
    if (Visible()) HideBrowser();
    else ShowBrowser();
}

// The key reaches the game's window as a message on the game's thread. A thread keyboard hook
// there sees every press, however short, without taking it from the game; the hook posts it
// to this thread. While the browser has the focus, its own window gets the key instead.
LRESULT CALLBACK GameKeyHook(int code, WPARAM wp, LPARAM lp) {
    bool press = !(lp & (1u << 31)) && !(lp & (1u << 30));  // a key going down, not a repeat
    if (code == HC_ACTION && press && wp == g_cfg.key && g_wnd) PostMessageW(g_wnd, WM_DT_TOGGLE, 0, 0);
    return CallNextHookEx(nullptr, code, wp, lp);
}

// ---- polling: the key hook, the join watch, the hint ----
void Poll() {
    ULONGLONG now = GetTickCount64();
    HWND game = GameWindow();
    static DWORD hookedThread = 0;
    static HHOOK hook = nullptr;
    if (game) {
        DWORD tid = GetWindowThreadProcessId(game, nullptr);
        if (tid != hookedThread) {
            if (hook) UnhookWindowsHookEx(hook);
            hook = SetWindowsHookExW(WH_KEYBOARD, GameKeyHook, nullptr, tid);
            hookedThread = tid;
            if (!hook) DT_WARN("browser: cannot hook the game's keyboard (error %lu); watching the key state", GetLastError());
        }
    }
    if (!hook) {  // fallback: may miss very short presses
        bool down = (GetAsyncKeyState(int(g_cfg.key)) & 0x8000) != 0;
        if (down && !g_keyDown && ForegroundIsOurs() && !(GetForegroundWindow() == g_wnd || Visible())) Toggle();
        g_keyDown = down;
    }
    if (Visible()) Position();

    // A join the game never took (its Steam dispatch is not running).
    if (std::uint64_t p = g_pendingJoin.load(); p && now - g_pendingSince > 5000 && g_pendingJoin.compare_exchange_strong(p, 0)) {
        g_watchId = 0;
        ShowToast("The game did not take the join. Try again from the main menu, or use Copy ID and the game's JOIN box.", 12);
    }
    // A join the game took but did not dial: it refuses joins while a site is open.
    if (g_watchId && g_takenAt && now - g_takenAt > 20000) {
        g_watchId = 0;
        DT_WARN("browser: the game took the join for %s but did not dial it", g_watchName.c_str());
        ShowToast("The game did not start the join. Go back to the main menu, then press " + g_cfg.keyName +
                  " and JOIN again.",
              12);
    }
    // A one-time hint once the game's window has been up for a few seconds.
    if (!g_hinted) {
        if (!g_gameSeenAt) {
            if (GameWindow()) g_gameSeenAt = now;
        } else if (now - g_gameSeenAt > 6000) {
            g_hinted = true;
            ShowToast("Server browser: press " + g_cfg.keyName, 6);
        }
    }
}

// ---- window procedures ----
LRESULT CALLBACK EditProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && wp == g_cfg.key) {
        if (!(lp & (1 << 30))) HideBrowser();
        return 0;
    }
    if (msg == WM_KEYDOWN) {
        if (wp == VK_RETURN) {
            PostMessageW(g_wnd, WM_COMMAND, kAdd, 0);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            HideBrowser();
            return 0;
        }
        if (wp == VK_TAB || wp == VK_DOWN) {
            SetFocus(g_wnd);
            return 0;
        }
    }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27 || wp == '\t')) return 0;  // no beep
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) InvalidateRect(g_wnd, nullptr, FALSE);
    return CallWindowProcW(g_editProc, w, msg, wp, lp);
}

LRESULT CALLBACK Proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    static HBRUSH fieldBrush = CreateSolidBrush(kPaperField);
    switch (msg) {
        case WM_CREATE: {
            g_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, w,
                                     HMENU(INT_PTR(kEdit)), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(g_edit, EM_SETLIMITTEXT, 255, 0);
            g_editProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(g_edit, GWLP_WNDPROC, LONG_PTR(EditProc)));
            MakeFonts();
            SetTimer(w, kTimerPoll, 50, nullptr);
            return 0;
        }
        case WM_CTLCOLOREDIT: {
            HDC dc = HDC(wp);
            SetTextColor(dc, kInk);
            SetBkColor(dc, kPaperField);
            return LRESULT(fieldBrush);
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(w, &ps);
            RECT rc;
            GetClientRect(w, &rc);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
            HGDIOBJ old = SelectObject(mem, bmp);
            Paint(mem, rc);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(w, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wp == kTimerPoll) Poll();
            else if (wp == kTimerRefresh) StartRefresh();
            return 0;
        case WM_MOUSEMOVE: {
            int h = HitAt(short(LOWORD(lp)), short(HIWORD(lp)));
            if (h != g_hover) {
                g_hover = h;
                InvalidateRect(w, nullptr, FALSE);
            }
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, w, 0};
            TrackMouseEvent(&t);
            return 0;
        }
        case WM_MOUSELEAVE:
            g_hover = kNone;
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_LBUTTONDOWN: {
            SetFocus(w);
            int h = HitAt(short(LOWORD(lp)), short(HIWORD(lp)));
            if (h >= kRow0) Select(h - kRow0);
            else if (h != kNone) Action(h);
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            int h = HitAt(short(LOWORD(lp)), short(HIWORD(lp)));
            if (h >= kRow0) {
                Select(h - kRow0);
                DoJoin();
            }
            return 0;
        }
        case WM_MOUSEWHEEL:
            g_scroll -= GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_SYSKEYDOWN:
            if (wp != g_cfg.key) break;
            [[fallthrough]];
        case WM_KEYDOWN:
            if (wp == g_cfg.key) {
                if (!(lp & (1 << 30))) HideBrowser();
                return 0;
            }
            switch (wp) {
                case VK_ESCAPE: HideBrowser(); break;
                case VK_UP: Select(g_sel - 1); break;
                case VK_DOWN: Select(g_sel + 1); break;
                case VK_RETURN: DoJoin(); break;
                case VK_DELETE: DoRemove(); break;
                case VK_F5: StartRefresh(); break;
                case VK_TAB: SetFocus(g_edit); break;
                case 'C':
                    if (GetKeyState(VK_CONTROL) & 0x8000) DoCopy();
                    break;
            }
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_COMMAND:
            if (LOWORD(wp) == kAdd) DoAdd();
            return 0;
        case WM_DT_TOGGLE: Toggle(); return 0;
        case WM_DT_REFRESHED: InvalidateRect(w, nullptr, FALSE); return 0;
        case WM_DT_ADDED: OnAdded(reinterpret_cast<AddResult*>(lp)); return 0;
        case WM_ACTIVATE:
            InvalidateRect(w, nullptr, FALSE);
            break;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

// The per-user folder the game keeps its data in (%APPDATA%\Dirt Town\). The server list lives
// there rather than in the game folder: a game reinstall wipes that folder, and it may need
// administrator rights to write.
std::string UserDataDir() {
    char appdata[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathA(nullptr, CSIDL_APPDATA, nullptr, 0, appdata))) return {};
    std::string dir = std::string(appdata) + "\\Dirt Town";
    CreateDirectoryA(dir.c_str(), nullptr);
    DWORD attr = GetFileAttributesA(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return {};
    return dir + "\\";
}

void Thread() {
    g_threadId = GetCurrentThreadId();
    if (g_cfg.listPath.empty()) {
        std::string user = UserDataDir();
        g_cfg.listPath = (user.empty() ? g_cfg.gameDir : user) + "dtservers.toml";
    }
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    {
        auto list = LoadServers(g_cfg.listPath);
        std::lock_guard lk(g_mu);
        g_list = std::move(list);
        if (!g_list.empty()) g_sel = 0;
    }
    LoadFonts();
    Gdiplus::GdiplusStartupInput gdiplusInput;
    if (Gdiplus::GdiplusStartup(&g_gdiplus, &gdiplusInput, nullptr) != Gdiplus::Ok)
        g_gdiplus = 0, DT_WARN("browser: GDI+ did not start; the panel draws without its pencil marks");
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
    wc.lpszClassName = L"dtclient_browser";
    RegisterClassW(&wc);
    g_wnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"Dirt Town servers", WS_POPUP | WS_CLIPCHILDREN, 0, 0,
                            kW, kH, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_wnd) {
        DT_ERROR("browser: cannot create its window (error %lu)", GetLastError());
        return;
    }
    DT_INFO("browser: ready, %zu saved server(s) in %s; %s opens it", g_list.size(), g_cfg.listPath.c_str(),
            g_cfg.keyName.c_str());
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    DestroyWindow(g_wnd);
    g_wnd = nullptr;
    if (g_gdiplus) Gdiplus::GdiplusShutdown(g_gdiplus);
    g_gdiplus = 0;
}

}  // namespace

void BrowserStart(const BrowserConfig& cfg) {
    if (!cfg.enabled || g_thread.joinable()) return;
    g_cfg = cfg;
    g_thread = std::thread(Thread);
}

void BrowserStop() {
    if (!g_thread.joinable()) return;
    if (DWORD id = g_threadId) PostThreadMessageW(id, WM_QUIT, 0, 0);
    g_thread.join();
}

void BrowserSetJoinHook(bool installed) { g_joinHook = installed; }

std::optional<std::uint64_t> TakeJoinRequest() {
    std::uint64_t id = g_pendingJoin.exchange(0);
    if (!id) return std::nullopt;
    g_takenAt = GetTickCount64();
    return id;
}

void BrowserNoteDial(std::uint64_t serverId) {
    if (g_watchId == serverId) {
        g_watchId = 0;
        DT_INFO("browser: the game is dialing the server it was asked to join");
    }
}

void BrowserSetConnectedCount(int n) { g_connected = n; }

}  // namespace dt::client
