// dtbrowser: the server browser (plan step A).
//
// Lists the servers in servers.toml, asks each one's info port for its name, site and players,
// and joins one of them: "Join" starts the game through Steam with +connect <server id>, and
// "Copy ID" puts the server ID on the clipboard for the game's own Join box, which takes a
// 17-digit Steam ID. Either way the dtclient mod turns that ID into a direct connection.
//
//   dtbrowser.exe               open the browser
//   dtbrowser.exe --id HOST:PORT  print the server ID for an address
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <regex>
#include <string>
#include <vector>

#include "../common/info_proto.h"
#include "../common/steamid_codec.h"
#include "../common/toml_lite.h"

namespace {

constexpr std::uint32_t kAppId = 5275590;
constexpr std::uint16_t kDefaultPort = 27015;

struct Server {
    std::string label;    // as written in servers.toml
    std::string address;  // host:port
    int infoPort = 0;     // 0 = game port + 1
    // live
    std::optional<dt::Endpoint> ep;
    std::string name, site, status = "not queried";
    int players = -1, cap = -1, pingMs = -1;
};

std::vector<Server> g_servers;
std::string g_file;
HWND g_main, g_list, g_edit;

enum { IDC_LIST = 100, IDC_EDIT, IDC_ADD, IDC_REMOVE, IDC_REFRESH, IDC_COPY, IDC_JOIN };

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

std::string ExeDir() {
    char buf[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string s(buf, n);
    return s.substr(0, s.find_last_of("\\/") + 1);
}

// "host:port" or "host" -> endpoint, resolving names with DNS.
std::optional<dt::Endpoint> Resolve(const std::string& address) {
    std::string host = address;
    std::uint16_t port = kDefaultPort;
    if (auto c = address.rfind(':'); c != std::string::npos) {
        host = address.substr(0, c);
        port = std::uint16_t(std::atoi(address.c_str() + c + 1));
    }
    if (auto ep = dt::ParseEndpoint(host, port)) return ep;
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return std::nullopt;
    auto sin = reinterpret_cast<sockaddr_in*>(res->ai_addr);
    dt::Endpoint ep{ntohl(sin->sin_addr.s_addr), port};
    freeaddrinfo(res);
    return ep;
}

void Load() {
    g_servers.clear();
    std::string err;
    auto doc = dt::toml::ParseFile(g_file, &err);
    if (!doc) return;
    auto it = doc->arrays.find("server");
    if (it == doc->arrays.end()) return;
    for (auto& t : it->second) {
        Server s;
        s.label = t.GetString("name");
        s.address = t.GetString("address");
        s.infoPort = int(t.GetInt("info_port", 0));
        if (!s.address.empty()) g_servers.push_back(s);
    }
}

void Save() {
    std::ofstream f(g_file, std::ios::trunc);
    f << "# Servers for dtbrowser. address is host:port of the game port; info_port defaults to port + 1.\n";
    for (auto& s : g_servers) {
        f << "\n[[server]]\n";
        if (!s.label.empty()) f << "name = \"" << s.label << "\"\n";
        f << "address = \"" << s.address << "\"\n";
        if (s.infoPort) f << "info_port = " << s.infoPort << "\n";
    }
}

std::string JsonField(const std::string& json, const char* key) {
    std::smatch m;
    std::regex re(std::string("\"") + key + "\":(\"((?:[^\"\\\\]|\\\\.)*)\"|[^,}]*)");
    if (!std::regex_search(json, m, re)) return "";
    return m[2].matched ? m[2].str() : m[1].str();
}

void Query() {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    std::mt19937 rng{std::random_device{}()};
    std::map<std::uint32_t, std::size_t> byNonce;
    std::map<std::size_t, std::chrono::steady_clock::time_point> sentAt;
    for (std::size_t i = 0; i < g_servers.size(); ++i) {
        auto& sv = g_servers[i];
        sv.ep = Resolve(sv.address);
        sv.status = sv.ep ? "no answer" : "cannot resolve";
        sv.players = sv.cap = sv.pingMs = -1;
        if (!sv.ep) continue;
        std::uint32_t nonce = rng();
        byNonce[nonce] = i;
        char req[dt::info::kRequestSize] = {};
        std::memcpy(req, dt::info::kRequestMagic, 4);
        std::memcpy(req + 4, &nonce, 4);
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = htonl(sv.ep->ip);
        to.sin_port = htons(u_short(sv.infoPort ? sv.infoPort : sv.ep->port + 1));
        sentAt[i] = std::chrono::steady_clock::now();
        sendto(s, req, sizeof req, 0, reinterpret_cast<sockaddr*>(&to), sizeof to);
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (!byNonce.empty() && std::chrono::steady_clock::now() < deadline) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s, &rd);
        timeval tv{0, 100000};
        if (select(0, &rd, nullptr, nullptr, &tv) <= 0) continue;
        char buf[dt::info::kMaxResponse + 16];
        int n = recv(s, buf, sizeof buf, 0);
        if (n < 8 || std::memcmp(buf, dt::info::kResponseMagic, 4) != 0) continue;
        std::uint32_t nonce;
        std::memcpy(&nonce, buf + 4, 4);
        auto it = byNonce.find(nonce);
        if (it == byNonce.end()) continue;
        auto& sv = g_servers[it->second];
        sv.pingMs = int(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                              sentAt[it->second]).count());
        std::string json(buf + 8, std::size_t(n - 8));
        sv.name = JsonField(json, "name");
        sv.site = JsonField(json, "site");
        sv.players = std::atoi(JsonField(json, "players").c_str());
        sv.cap = std::atoi(JsonField(json, "cap").c_str());
        sv.status = JsonField(json, "hosting") == "true" ? "open" : "starting";
        byNonce.erase(it);
    }
    closesocket(s);
}

void Fill() {
    ListView_DeleteAllItems(g_list);
    for (std::size_t i = 0; i < g_servers.size(); ++i) {
        auto& s = g_servers[i];
        std::wstring cols[6] = {
            W(s.name.empty() ? (s.label.empty() ? s.address : s.label) : s.name),
            W(s.address),
            s.players >= 0 ? std::to_wstring(s.players) + L"/" + std::to_wstring(s.cap) : L"",
            W(s.site),
            s.pingMs >= 0 ? std::to_wstring(s.pingMs) + L" ms" : L"",
            W(s.status),
        };
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = int(i);
        it.pszText = cols[0].data();
        ListView_InsertItem(g_list, &it);
        for (int c = 1; c < 6; ++c) ListView_SetItemText(g_list, int(i), c, cols[c].data());
    }
}

int Selected() { return ListView_GetNextItem(g_list, -1, LVNI_SELECTED); }

std::optional<std::uint64_t> SelectedId() {
    int i = Selected();
    if (i < 0 || std::size_t(i) >= g_servers.size()) return std::nullopt;
    auto& s = g_servers[std::size_t(i)];
    if (!s.ep) s.ep = Resolve(s.address);
    if (!s.ep) return std::nullopt;
    return dt::EncodeId(dt::IdKind::Server, *s.ep);
}

void CopyText(const std::string& text) {
    if (!OpenClipboard(g_main)) return;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1);
    std::memcpy(GlobalLock(h), text.c_str(), text.size() + 1);
    GlobalUnlock(h);
    SetClipboardData(CF_TEXT, h);
    CloseClipboard();
}

void OnCommand(int id) {
    switch (id) {
        case IDC_ADD: {
            wchar_t buf[256];
            GetWindowTextW(g_edit, buf, 256);
            std::string addr = U(buf);
            if (addr.empty()) return;
            if (!Resolve(addr)) {
                MessageBoxW(g_main, L"That address does not resolve. Use host:port, for example 203.0.113.10:27015.",
                            L"dtbrowser", MB_ICONWARNING);
                return;
            }
            Server s;
            s.address = addr;
            g_servers.push_back(s);
            Save();
            SetWindowTextW(g_edit, L"");
            Query();
            Fill();
            break;
        }
        case IDC_REMOVE: {
            int i = Selected();
            if (i < 0) return;
            g_servers.erase(g_servers.begin() + i);
            Save();
            Fill();
            break;
        }
        case IDC_REFRESH:
            Query();
            Fill();
            break;
        case IDC_COPY:
            if (auto sid = SelectedId()) {
                CopyText(std::to_string(*sid));
                MessageBoxW(g_main, (L"Copied " + std::to_wstring(*sid) + L".\nPaste it into the game's Join box.").c_str(),
                            L"dtbrowser", MB_ICONINFORMATION);
            }
            break;
        case IDC_JOIN:
            if (auto sid = SelectedId()) {
                std::wstring url = L"steam://run/" + std::to_wstring(kAppId) + L"//+connect%20" + std::to_wstring(*sid) + L"/";
                ShellExecuteW(g_main, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            break;
    }
}

HWND Button(HWND parent, const wchar_t* text, int id, int x, int y, int w) {
    return CreateWindowW(L"BUTTON", text, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, x, y, w, 28, parent,
                         HMENU(INT_PTR(id)), nullptr, nullptr);
}

void Layout(HWND w) {
    RECT rc;
    GetClientRect(w, &rc);
    int bottom = rc.bottom - 40;
    MoveWindow(g_list, 8, 8, rc.right - 16, bottom - 16, TRUE);
    int y = bottom;
    MoveWindow(g_edit, 8, y, 220, 26, TRUE);
    int x = 236;
    for (int id : {IDC_ADD, IDC_REMOVE, IDC_REFRESH, IDC_COPY, IDC_JOIN}) {
        MoveWindow(GetDlgItem(w, id), x, y - 1, 90, 28, TRUE);
        x += 96;
    }
}

LRESULT CALLBACK Proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                     WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 0, 0,
                                     w, HMENU(INT_PTR(IDC_LIST)), nullptr, nullptr);
            ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
            const wchar_t* names[] = {L"Server", L"Address", L"Players", L"Site", L"Ping", L"Status"};
            int widths[] = {220, 170, 70, 150, 70, 90};
            for (int c = 0; c < 6; ++c) {
                LVCOLUMNW col{};
                col.mask = LVCF_TEXT | LVCF_WIDTH;
                col.pszText = const_cast<wchar_t*>(names[c]);
                col.cx = widths[c];
                ListView_InsertColumn(g_list, c, &col);
            }
            g_edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, w,
                                     HMENU(INT_PTR(IDC_EDIT)), nullptr, nullptr);
            SendMessageW(g_edit, EM_SETCUEBANNER, TRUE, LPARAM(L"host:port"));
            Button(w, L"Add", IDC_ADD, 0, 0, 90);
            Button(w, L"Remove", IDC_REMOVE, 0, 0, 90);
            Button(w, L"Refresh", IDC_REFRESH, 0, 0, 90);
            Button(w, L"Copy ID", IDC_COPY, 0, 0, 90);
            Button(w, L"Join", IDC_JOIN, 0, 0, 90);
            HFONT font = HFONT(GetStockObject(DEFAULT_GUI_FONT));
            EnumChildWindows(w, [](HWND c, LPARAM f) { SendMessageW(c, WM_SETFONT, WPARAM(f), TRUE); return TRUE; },
                             LPARAM(font));
            return 0;
        }
        case WM_SIZE: Layout(w); return 0;
        case WM_COMMAND: OnCommand(LOWORD(wp)); return 0;
        case WM_NOTIFY: {
            auto nm = reinterpret_cast<NMHDR*>(lp);
            if (nm->idFrom == IDC_LIST && nm->code == NM_DBLCLK) OnCommand(IDC_JOIN);
            return 0;
        }
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

int PrintId(const std::string& address) {
    auto ep = Resolve(address);
    std::string out = ep ? std::to_string(dt::EncodeId(dt::IdKind::Server, *ep)) + "  (" + dt::FormatEndpoint(*ep) + ")\n"
                         : "cannot resolve " + address + "\n";
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        DWORD wr;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), out.c_str(), DWORD(out.size()), &wr, nullptr);
    } else {
        MessageBoxA(nullptr, out.c_str(), "dtbrowser", MB_OK);
    }
    return ep ? 0 : 1;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc >= 3 && std::wstring(argv[1]) == L"--id") return PrintId(U(argv[2]));

    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&icc);
    g_file = ExeDir() + "servers.toml";
    Load();

    WNDCLASSW wc{};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = HBRUSH(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"dtbrowser";
    RegisterClassW(&wc);
    g_main = CreateWindowW(wc.lpszClassName, L"Dirt Town servers", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 820,
                           440, nullptr, nullptr, inst, nullptr);
    ShowWindow(g_main, show);
    Query();
    Fill();
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
