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
#include <thread>
#include <vector>

#include "../common/filehash.h"
#include "../common/log.h"
#include "../common/modstate.h"
#include "serverlist.h"
#include "toast.h"

namespace dt::client {

namespace {

// ---- messages, ids, palette ----
constexpr UINT WM_DT_REFRESHED = WM_APP + 10;
constexpr UINT WM_DT_ADDED = WM_APP + 11;
constexpr UINT WM_DT_HASHED = WM_APP + 12;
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

constexpr COLORREF kBg = RGB(24, 22, 18);
constexpr COLORREF kPanelEdge = RGB(214, 160, 72);
constexpr COLORREF kText = RGB(240, 232, 214);
constexpr COLORREF kMuted = RGB(150, 140, 122);
constexpr COLORREF kAmber = RGB(214, 160, 72);
constexpr COLORREF kGood = RGB(126, 196, 112);
constexpr COLORREF kBad = RGB(222, 110, 86);
constexpr COLORREF kRowHover = RGB(38, 34, 28);
constexpr COLORREF kRowSel = RGB(58, 46, 28);
constexpr COLORREF kButton = RGB(44, 40, 33);
constexpr COLORREF kButtonHover = RGB(66, 58, 44);
constexpr COLORREF kField = RGB(14, 13, 11);
constexpr COLORREF kLine = RGB(64, 58, 48);

// Logical size of the panel; everything is multiplied by the scale.
constexpr int kW = 880, kH = 540, kPad = 22, kRowH = 52;

enum class MsgKind { Info, Good, Warn, Bad };

// ---- shared state ----
BrowserConfig g_cfg;
std::thread g_thread;
std::atomic<DWORD> g_threadId{0};
HWND g_wnd = nullptr, g_edit = nullptr;
WNDPROC g_editProc = nullptr;

std::mutex g_mu;                   // guards g_list and g_myData
std::vector<ServerEntry> g_list;
std::string g_myData;              // our data.pack fingerprint; empty until hashed
std::optional<std::vector<std::string>> g_myMods;  // our Mod Manager mods; nullopt: no manager here
bool g_hashFailed = false;
std::atomic<bool> g_refreshing{false};
std::atomic<bool> g_hashStarted{false};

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
std::uint64_t g_confirmId = 0;  // JOIN pressed once on a server whose data differs
ULONGLONG g_confirmUntil = 0;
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
    HFONT title = nullptr, name = nullptr, body = nullptr, caption = nullptr, button = nullptr;
    double scale = 0;
} g_fonts;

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

enum class Mods { Unknown, Checking, Same, Different };

Mods CompareMods(const ServerEntry& s, const std::string& mine, bool hashFailed) {
    if (!s.answered || s.data.empty() || hashFailed) return Mods::Unknown;
    if (mine.empty()) return Mods::Checking;
    return s.data == mine ? Mods::Same : Mods::Different;
}

std::string NameList(const std::vector<std::string>& names, std::size_t more = 0) {
    constexpr std::size_t kShow = 4;
    std::string o;
    for (std::size_t i = 0; i < names.size() && i < kShow; ++i) o += (i ? ", " : "") + names[i];
    more += names.size() > kShow ? names.size() - kShow : 0;
    if (more) o += " and " + std::to_string(more) + " more";
    return o;
}

// What to change, for a server whose game data differs from ours. Names the Dirt Town Mod
// Manager mods to turn on or off when the server reports its list.
std::string ModsAdvice(const ServerEntry& s, const std::optional<std::vector<std::string>>& myMods) {
    const char* generic =
        "This server runs different game data: its mods differ from yours, and the game refuses a join when the "
        "data differs. Enable the same mods as the server (in the Dirt Town Mod Manager, for example).";
    if (s.modCount < 0) return generic;
    std::vector<std::string> mine = myMods ? *myMods : std::vector<std::string>{};
    if (s.modCount == 0)
        return mine.empty() ? "This server runs the unmodded game, but your game data differs. Restore the vanilla "
                              "game (no mods, Apply in the Dirt Town Mod Manager), or verify the files in Steam."
                            : "This server runs the unmodded game. Turn off your mods (" + NameList(mine) +
                                  ") in the Dirt Town Mod Manager, then Apply & Launch.";
    auto has = [](const std::vector<std::string>& v, const std::string& n) {
        return std::find(v.begin(), v.end(), n) != v.end();
    };
    bool partial = s.mods.size() < std::size_t(s.modCount);
    std::vector<std::string> turnOn, turnOff;
    for (auto& m : s.mods)
        if (!has(mine, m)) turnOn.push_back(m);
    if (!partial)
        for (auto& m : mine)
            if (!has(s.mods, m)) turnOff.push_back(m);
    std::size_t unseen = partial ? std::size_t(s.modCount) - s.mods.size() : 0;
    if (!turnOn.empty() || !turnOff.empty()) {
        std::string o = "This server runs other mods.";
        if (!turnOn.empty()) o += " Turn on: " + NameList(turnOn, unseen) + ".";
        else if (unseen) o += " It runs " + std::to_string(s.modCount) + " mods; not all fit in its answer.";
        if (!turnOff.empty()) o += " Turn off: " + NameList(turnOff) + ".";
        return o + " Then Apply & Launch in the Dirt Town Mod Manager.";
    }
    if (!partial && mine != s.mods)
        return "Same mods as this server, in another order. Put them in this order in the Dirt Town Mod "
               "Manager, then Apply & Launch: " + NameList(s.mods) + ".";
    return "Same mods as this server, but the game data still differs: a mod's version or settings differ, or the "
           "Mod Manager has not applied your last change. Match them, then Apply & Launch.";
}

// ---- background work ----
void StartHash() {
    if (g_hashStarted.exchange(true)) return;
    std::thread([] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        ULONGLONG t0 = GetTickCount64();
        auto mods = ReadEnabledMods(g_cfg.gameDir);
        auto h = HashFile(g_cfg.dataPack);
        {
            std::lock_guard lk(g_mu);
            g_myMods = mods;
            if (h) g_myData = HashHex(*h);
            else g_hashFailed = true;
        }
        if (mods) DT_INFO("browser: Mod Manager state: %zu mod(s) enabled%s%s", mods->size(), mods->empty() ? "" : ": ",
                          JoinMods(*mods, 4096).c_str());
        if (h) DT_INFO("browser: data.pack fingerprint %s (%llu ms)", HashHex(*h).c_str(), GetTickCount64() - t0);
        else DT_WARN("browser: cannot read %s; mods are not compared", g_cfg.dataPack.c_str());
        if (g_wnd) PostMessageW(g_wnd, WM_DT_HASHED, 0, 0);
    }).detach();
}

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
    if (g_connected > 0)
        return SetMsg("You are on a server already. Leave it (Esc, leave game), then join from the main menu.",
                      MsgKind::Warn);
    if (!g_joinHook)
        return SetMsg("This game build does not take join requests from the mod. Use Copy ID, then paste the ID "
                      "in the game's JOIN box.",
                      MsgKind::Warn);
    std::uint64_t id = EncodeId(IdKind::Server, *s->ep);
    Mods mods;
    std::string advice;
    {
        std::lock_guard lk(g_mu);
        mods = CompareMods(*s, g_myData, g_hashFailed);
        if (mods == Mods::Different) advice = ModsAdvice(*s, g_myMods);
    }
    ULONGLONG now = GetTickCount64();
    if (mods == Mods::Different && !(g_confirmId == id && now < g_confirmUntil)) {
        g_confirmId = id;
        g_confirmUntil = now + 8000;
        return SetMsg(advice + " Press JOIN again to try anyway.", MsgKind::Warn);
    }
    g_confirmId = 0;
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
    for (HFONT f : {g_fonts.title, g_fonts.name, g_fonts.body, g_fonts.caption, g_fonts.button})
        if (f) DeleteObject(f);
    auto mk = [](int px, int weight) {
        return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    };
    g_fonts.title = mk(28, FW_BOLD);
    g_fonts.name = mk(18, FW_SEMIBOLD);
    g_fonts.body = mk(16, FW_NORMAL);
    g_fonts.caption = mk(13, FW_SEMIBOLD);
    g_fonts.button = mk(16, FW_SEMIBOLD);
    g_fonts.scale = g_scale;
    if (g_edit) SendMessageW(g_edit, WM_SETFONT, WPARAM(g_fonts.body), TRUE);
}

RECT R(int x, int y, int w, int h) { return RECT{S(x), S(y), S(x + w), S(y + h)}; }

// Row area, in logical units.
constexpr int kListTop = 104;
int ListBottom() { return kH - 150; }
int VisibleRows() { return std::max(1, (ListBottom() - kListTop) / kRowH); }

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
        HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, S(18), S(18));
        SetWindowRgn(g_wnd, rgn, TRUE);
        RECT er = R(kPad + 6, kH - 97, 308, 22);
        SetWindowPos(g_edit, nullptr, er.left, er.top, er.right - er.left, er.bottom - er.top, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(g_wnd, nullptr, FALSE);
    }
}

void Fill(HDC dc, const RECT& r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

void RoundBox(HDC dc, const RECT& r, COLORREF fill, COLORREF edge, int radius, int penW = 1) {
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, penW, edge);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
}

void Text(HDC dc, const std::string& s, RECT r, HFONT f, COLORREF c, UINT flags = DT_LEFT) {
    SelectObject(dc, f);
    SetTextColor(dc, c);
    std::wstring w = W(s);
    DrawTextW(dc, w.c_str(), int(w.size()), &r, flags | DT_NOPREFIX | DT_END_ELLIPSIS | DT_SINGLELINE | DT_VCENTER);
}

void Dot(HDC dc, int cx, int cy, int rad, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
}

void Button(HDC dc, int id, RECT r, const char* label, bool primary, bool enabled) {
    bool hover = enabled && g_hover == id;
    COLORREF fill = primary ? (hover ? RGB(236, 184, 94) : kAmber) : (hover ? kButtonHover : kButton);
    COLORREF edge = primary ? kAmber : (hover ? kAmber : kLine);
    COLORREF text = primary ? RGB(28, 22, 12) : kText;
    if (!enabled) {
        fill = kButton;
        edge = kLine;
        text = RGB(96, 90, 80);
    }
    RoundBox(dc, r, fill, edge, S(10));
    Text(dc, label, r, g_fonts.button, text, DT_CENTER);
    if (enabled) g_hits.push_back({r, id});
}

void Paint(HDC dc, const RECT& rc) {
    g_hits.clear();
    std::vector<ServerEntry> list;
    std::string mine;
    std::optional<std::vector<std::string>> myMods;
    bool hashFailed;
    {
        std::lock_guard lk(g_mu);
        list = g_list;
        mine = g_myData;
        myMods = g_myMods;
        hashFailed = g_hashFailed;
    }
    if (g_sel >= int(list.size())) g_sel = int(list.size()) - 1;
    SetBkMode(dc, TRANSPARENT);
    Fill(dc, rc, kBg);
    HGDIOBJ op = SelectObject(dc, CreatePen(PS_SOLID, std::max(1, S(2)), kPanelEdge));
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, rc.left + 1, rc.top + 1, rc.right - 1, rc.bottom - 1, S(18), S(18));
    SelectObject(dc, ob);
    DeleteObject(SelectObject(dc, op));

    // Header.
    Text(dc, "SERVERS", R(kPad, 14, 300, 40), g_fonts.title, kAmber);
    std::string sub = g_refreshing ? "asking servers..." : std::to_string(list.size()) + (list.size() == 1 ? " server" : " servers");
    Text(dc, sub, R(kPad + 150, 20, 260, 32), g_fonts.body, kMuted);
    Text(dc, g_cfg.keyName + " or Esc to close", R(kW - kPad - 300, 20, 250, 32), g_fonts.body, kMuted, DT_RIGHT);
    RECT xr = R(kW - kPad - 36, 18, 36, 36);
    if (g_hover == kClose) RoundBox(dc, xr, kButtonHover, kLine, S(8));
    Text(dc, "\xC3\x97", xr, g_fonts.title, g_hover == kClose ? kText : kMuted, DT_CENTER);  // U+00D7
    g_hits.push_back({xr, kClose});
    Fill(dc, R(kPad, 64, kW - 2 * kPad, 1), kLine);

    // Column heads.
    struct Col {
        const char* name;
        int x, w;
        UINT align;
    };
    const Col cols[] = {{"SERVER", kPad + 34, 330, DT_LEFT},
                        {"SITE", 410, 170, DT_LEFT},
                        {"PLAYERS", 586, 80, DT_RIGHT},
                        {"PING", 676, 70, DT_RIGHT},
                        {"MODS", 762, kW - kPad - 762, DT_LEFT}};
    for (auto& c : cols) Text(dc, c.name, R(c.x, 74, c.w, 24), g_fonts.caption, kMuted, c.align);

    // Rows.
    int vis = VisibleRows();
    g_scroll = std::clamp(g_scroll, 0, std::max(0, int(list.size()) - vis));
    if (g_sel >= 0) {
        if (g_sel < g_scroll) g_scroll = g_sel;
        if (g_sel >= g_scroll + vis) g_scroll = g_sel - vis + 1;
    }
    HRGN clip = CreateRectRgn(S(kPad), S(kListTop), S(kW - kPad), S(ListBottom()));
    SelectClipRgn(dc, clip);
    if (list.empty()) {
        Text(dc, "No servers yet.", R(kPad, kListTop + 30, kW - 2 * kPad, 30), g_fonts.name, kText, DT_CENTER);
        Text(dc, "Type a server's address (host:port) or its server ID below, then press Add.",
             R(kPad, kListTop + 62, kW - 2 * kPad, 26), g_fonts.body, kMuted, DT_CENTER);
    }
    for (int i = g_scroll; i < int(list.size()) && i < g_scroll + vis; ++i) {
        auto& s = list[std::size_t(i)];
        int y = kListTop + (i - g_scroll) * kRowH;
        RECT row = R(kPad, y, kW - 2 * kPad, kRowH - 4);
        if (i == g_sel) {
            RoundBox(dc, row, kRowSel, kRowSel, S(8));
            Fill(dc, R(kPad, y + 8, 3, kRowH - 20), kAmber);
        } else if (g_hover == kRow0 + i) {
            RoundBox(dc, row, kRowHover, kRowHover, S(8));
        }
        g_hits.push_back({row, kRow0 + i});
        COLORREF dot = s.answered ? (s.hosting ? kGood : kAmber) : (s.status == "address not found" ? kBad : kMuted);
        Dot(dc, S(kPad + 18), S(y + 17), std::max(3, S(5)), dot);
        Text(dc, DisplayName(s), R(kPad + 34, y + 4, 360, 26), g_fonts.name, kText);
        std::string second = s.address + "  \xC2\xB7  " + s.status;  // U+00B7
        Text(dc, second, R(kPad + 34, y + 26, 360, 20), g_fonts.body, kMuted);
        if (s.answered) {
            Text(dc, s.site, R(410, y + 4, 170, 26), g_fonts.body, kText);
            Text(dc, std::to_string(s.players) + " / " + std::to_string(s.cap), R(586, y + 4, 80, 26), g_fonts.body,
                 s.players >= s.cap && s.cap > 0 ? kAmber : kText, DT_RIGHT);
            Text(dc, std::to_string(s.pingMs) + " ms", R(676, y + 4, 70, 26), g_fonts.body,
                 s.pingMs > 150 ? kAmber : kText, DT_RIGHT);
        }
        const char* modsText = "";
        COLORREF modsColor = kMuted;
        switch (CompareMods(s, mine, hashFailed)) {
            case Mods::Same: modsText = "same"; modsColor = kGood; break;
            case Mods::Different: modsText = "different"; modsColor = kBad; break;
            case Mods::Checking: modsText = "checking..."; break;
            case Mods::Unknown: modsText = s.answered ? "not reported" : ""; break;
        }
        Text(dc, modsText, R(762, y + 4, kW - kPad - 762, 26), g_fonts.body, modsColor);
    }
    SelectClipRgn(dc, nullptr);
    DeleteObject(clip);
    if (int(list.size()) > vis) {  // scroll bar
        int track = ListBottom() - kListTop;
        int th = std::max(24, track * vis / int(list.size()));
        int ty = kListTop + (track - th) * g_scroll / std::max(1, int(list.size()) - vis);
        RoundBox(dc, R(kW - kPad - 4, ty, 4, th), kLine, kLine, S(4));
    }
    Fill(dc, R(kPad, ListBottom() + 6, kW - 2 * kPad, 1), kLine);

    // Add box and buttons.
    Text(dc, "ADD A SERVER: ADDRESS (HOST:PORT) OR SERVER ID", R(kPad, kH - 132, 420, 24), g_fonts.caption, kMuted);
    RoundBox(dc, R(kPad - 4, kH - 106, 324, 40), kField, GetFocus() == g_edit ? kAmber : kLine, S(8));
    Button(dc, kAdd, R(kPad + 330, kH - 106, 80, 40), "Add", false, true);
    bool sel = g_sel >= 0;
    int bx = kW - kPad;
    bx -= 120;
    Button(dc, kJoin, R(bx, kH - 106, 120, 40), "JOIN", true, sel);
    bx -= 98;
    Button(dc, kCopy, R(bx, kH - 106, 90, 40), "Copy ID", false, sel);
    bx -= 98;
    Button(dc, kRefresh, R(bx, kH - 106, 90, 40), "Refresh", false, !g_refreshing && !list.empty());
    bx -= 98;
    Button(dc, kRemove, R(bx, kH - 106, 90, 40), "Remove", false, sel);

    // Message line.
    std::string msg = g_msg;
    COLORREF mc = g_msgKind == MsgKind::Good ? kGood : g_msgKind == MsgKind::Warn ? kAmber : g_msgKind == MsgKind::Bad ? kBad : kMuted;
    if (msg.empty()) {
        mc = kMuted;
        msg = "Double-click a server or press JOIN. Join from the main menu; joining from inside a site does not work.";
        if (sel && CompareMods(list[std::size_t(g_sel)], mine, hashFailed) == Mods::Different) {
            msg = ModsAdvice(list[std::size_t(g_sel)], myMods);
            mc = kAmber;
        }
    }
    SelectObject(dc, g_fonts.body);
    SetTextColor(dc, mc);
    std::wstring wm = W(msg);
    RECT mr = R(kPad, kH - 58, kW - 2 * kPad, 44);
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
    StartHash();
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
    static HBRUSH fieldBrush = CreateSolidBrush(kField);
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
            SetTextColor(dc, kText);
            SetBkColor(dc, kField);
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
        case WM_DT_REFRESHED:
        case WM_DT_HASHED: InvalidateRect(w, nullptr, FALSE); return 0;
        case WM_DT_ADDED: OnAdded(reinterpret_cast<AddResult*>(lp)); return 0;
        case WM_ACTIVATE:
            InvalidateRect(w, nullptr, FALSE);
            break;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

// The per-user folder the game keeps its data in (%APPDATA%\Dirt Town\). The server list lives
// there rather than in the game folder: mod managers rewrite and restore that folder, and it may
// need administrator rights to write.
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
