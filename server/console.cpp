// Admin console. Commands arrive from stdin and from a loopback TCP port (for systemd's ExecStop
// and for Windows, where a GUI game has no stdin). They run on the game's main thread, from the
// RunFrame tick, so they can touch game and network state safely.
//
// TCP protocol: one command per line; the reply is zero or more lines ended by a line holding ".".
// With control_password set, the first line must be "auth <password>".
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <optional>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

#include "../common/log.h"
#include "server.h"

namespace dt::srv {

namespace {

struct Reply {
    std::mutex mu;
    std::condition_variable cv;
    std::string text;
    bool done = false;
};

struct Cmd {
    std::string line;
    std::shared_ptr<Reply> reply;  // null for stdin: output goes to the log
};

std::mutex g_mu;
std::deque<Cmd> g_queue;
std::atomic<bool> g_running{false};
SOCKET g_listen = INVALID_SOCKET;
std::thread g_tcpThread, g_stdinThread;

void Enqueue(Cmd c) {
    std::lock_guard lk(g_mu);
    g_queue.push_back(std::move(c));
}

std::vector<std::string> Split(const std::string& s) {
    std::istringstream in(s);
    std::vector<std::string> out;
    std::string w;
    while (in >> w) out.push_back(w);
    return out;
}

std::string RestAfter(const std::string& line, int words) {
    std::size_t i = 0;
    for (int w = 0; w < words; ++w) {
        i = line.find_first_not_of(" \t", i);
        if (i == std::string::npos) return "";
        i = line.find_first_of(" \t", i);
        if (i == std::string::npos) return "";
    }
    i = line.find_first_not_of(" \t", i);
    return i == std::string::npos ? "" : line.substr(i);
}

std::string Fmt(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return buf;
}

// Finds a player by table index (as "players" prints it), connection handle or SteamID.
std::optional<PlayerRow> FindPlayer(const std::string& key) {
    auto rows = NetPlayers();
    try {
        std::size_t used = 0;
        auto v = std::stoull(key, &used);
        if (used != key.size()) return std::nullopt;
        if (v < rows.size()) return rows[v];
        for (auto& r : rows)
            if (r.conn == v || r.steamId == v) return r;
    } catch (...) {
    }
    return std::nullopt;
}

const char* StateName(int s) {
    switch (s) {
        case 1: return "connecting";
        case 2: return "finding route";
        case 3: return "connected";
        case 4: return "closed by peer";
        case 5: return "problem";
        default: return "none";
    }
}

std::string Execute(const std::string& line) {
    auto w = Split(line);
    if (w.empty()) return "";
    const std::string& c = w[0];
    std::ostringstream o;
    if (c == "help") {
        o << "status | invite | players | kick <player> [reason] | ban <player|steamid|ip|cidr> [reason] | banip <player|ip|cidr> [reason] | unban <steamid|ip|cidr>\n"
             "bans | whitelist [on|off|list|reload|add|remove] | say <text> | motd [text] | cap [n] | hide [on|off]\n"
             "patches | map [on|off|now|probe] | json | save | stop [seconds] [reason]\n"
             "<player> is the index from 'players', a connection handle or a SteamID";
    } else if (c == "status") {
        const auto& cfg = Cfg();
        o << Fmt("name      %s\n", cfg.name.c_str());
        o << Fmt("join      +connect %llu   (%s)\n", ServerSteamId(), FormatEndpoint(cfg.publicEndpoint).c_str());
        if (NativeSteamRequested()) {
            const auto id = NativeSteamId();
            o << Fmt("steam     %s\n", !id ? "offline" : ((id >> 52) & 15) == 3 ? "persistent (GSLT)" : "anonymous");
        }
        if (CurrentFps() > 0) o << Fmt("fps       %d (active %d, idle %d)\n", CurrentFps(), cfg.maxFps, cfg.idleFps);
        else o << "fps       unverified\n";
        o << Fmt("hosting   %s\n", NetIsHosting() ? "yes" : (NetAvailable() ? "no (the game has not opened a session)" : "no (GNS not loaded)"));
        o << Fmt("players   %d connected, cap %d including the server's own seat\n", NetPlayerCount(), CurrentCap());
        o << Fmt("site      %s\n", QuerySite().c_str());
        o << Fmt("host      %s\n", DirectHostState().c_str());
        o << Fmt("autohost  %s\n", AutohostState().c_str());
        o << Fmt("uptime    %.0f s\n", NowS());
        o << Fmt("stop      %s", StopPending() ? "pending" : "no");
    } else if (c == "players") {
        auto rows = NetPlayers();
        if (rows.empty()) return "no players";
        o << Fmt("%-3s %-10s %-20s %-18s %-22s %-13s %5s %5s %6s", "#", "conn", "name", "steamid", "address", "state", "ping", "qual", "time");
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto& r = rows[i];
            o << "\n"
              << Fmt("%-3zu %-10u %-20s %-18llu %-22s %-13s %5d %5.2f %5.0fs", i, r.conn,
                     r.name.empty() ? "(no dtclient)" : r.name.c_str(), r.steamId, r.address.c_str(), StateName(r.state),
                     r.pingMs, r.quality, r.connectedS);
        }
    } else if (c == "kick") {
        if (w.size() < 2) return "usage: kick <player> [reason]";
        auto p = FindPlayer(w[1]);
        if (!p) return "no such player";
        std::string reason = RestAfter(line, 2);
        if (reason.empty()) reason = "kicked by the server";
        return NetKick(p->conn, reason) ? Fmt("kicking %u", p->conn) : "could not kick";
    } else if (c == "ban") {
        if (w.size() < 2) return "usage: ban <player|steamid|ip|cidr> [reason]";
        std::string reason = RestAfter(line, 2);
        std::string entry = w[1];
        auto p = FindPlayer(w[1]);
        if (p && w[1].size() < 6) {  // an index or handle, not a SteamID
            bool addressOnly = DecodeId(p->steamId, IdKind::AddressOnlyPeer).has_value();
            entry = addressOnly ? p->address.substr(0, p->address.find(':')) : std::to_string(p->steamId);
        }
        if (!BansAdd(entry, reason)) return "cannot ban '" + entry + "': not a SteamID64, IPv4 address, or IPv4 CIDR";
        o << "banned " << entry;
        if (p) NetKick(p->conn, reason.empty() ? "banned" : "banned: " + reason);
    } else if (c == "banip") {
        if (w.size() < 2) return "usage: banip <player|ip|cidr> [reason]";
        std::string reason = RestAfter(line, 2);
        std::string entry = w[1];
        auto p = FindPlayer(w[1]);
        if (p) {
            entry = p->address.substr(0, p->address.find(':'));
        } else if (entry.find('.') == std::string::npos) {
            return "cannot banip '" + entry + "': not a connected player, IPv4 address, or IPv4 CIDR";
        }
        if (!BansAdd(entry, reason)) return "cannot banip '" + entry + "': not an IPv4 address or IPv4 CIDR";
        o << "banned ip " << entry;
        for (const auto& row : NetPlayers()) {
            auto ipStr = row.address.substr(0, row.address.find(':'));
            auto ep = ParseEndpoint(ipStr, 1);
            if (ep && BansMatch(0, ep->ip)) NetKick(row.conn, reason.empty() ? "banned" : "banned: " + reason);
        }
    } else if (c == "unban") {
        if (w.size() < 2) return "usage: unban <steamid|ip|cidr>";
        return BansRemove(w[1]) ? "unbanned " + w[1] : "not in the ban list";
    } else if (c == "bans") {
        auto l = BansList();
        if (l.empty()) return "the ban list is empty";
        for (std::size_t i = 0; i < l.size(); ++i) o << (i ? "\n" : "") << l[i];
    } else if (c == "whitelist") {
        if (w.size() < 2) {
            auto l = WhitelistList();
            o << "whitelist is " << (WhitelistEnabled() ? "ON" : "off") << " (" << l.size() << " entry/entries)";
            for (const auto& entry : l) o << "\n  " << entry;
        } else if (w[1] == "on" || w[1] == "1" || w[1] == "true") {
            WhitelistSetEnabled(true);
            return "whitelist ON";
        } else if (w[1] == "off" || w[1] == "0" || w[1] == "false") {
            WhitelistSetEnabled(false);
            return "whitelist off";
        } else if (w[1] == "reload") {
            WhitelistLoad();
            return Fmt("whitelist reloaded (%zu entries, %s)", WhitelistList().size(),
                       WhitelistEnabled() ? "ON" : "off");
        } else if (w[1] == "list") {
            auto l = WhitelistList();
            if (l.empty()) return "the whitelist is empty";
            for (std::size_t i = 0; i < l.size(); ++i) o << (i ? "\n" : "") << l[i];
        } else if (w[1] == "add") {
            if (w.size() < 3) return "usage: whitelist add <steamid|ip> [note]";
            std::string note = RestAfter(line, 3);
            if (!WhitelistAdd(w[2], note)) return "cannot add '" + w[2] + "': not a SteamID64 or IPv4 address";
            return "whitelisted " + w[2];
        } else if (w[1] == "remove" || w[1] == "del") {
            if (w.size() < 3) return "usage: whitelist remove <steamid|ip>";
            return WhitelistRemove(w[2]) ? "removed " + w[2] + " from whitelist" : "not in the whitelist";
        } else {
            return "usage: whitelist [on|off|list|reload|add <steamid|ip> [note]|remove <steamid|ip>]";
        }
    } else if (c == "say") {
        std::string text = RestAfter(line, 1);
        if (text.empty()) return "usage: say <text>";
        NetSay(text);
        return "sent to players with dtclient";
    } else if (c == "motd") {
        std::string text = RestAfter(line, 1);
        if (text.empty()) return "motd: " + Cfg().motd;
        Cfg().motd = text;
        NetSetMotd(text);
        return "motd set";
    } else if (c == "cap") {
        if (w.size() < 2) return Fmt("cap %d (including the server's own seat)", CurrentCap());
        std::string detail;
        bool ok = PatchSetCap(std::atoi(w[1].c_str()), &detail);
        return (ok ? "" : "cap unchanged: ") + detail;
    } else if (c == "hide") {
        if (w.size() < 2) return Fmt("hide %s", HideApplied() ? "on" : "off");
        bool on = w[1] == "on" || w[1] == "1" || w[1] == "true";
        if (!on && w[1] != "off" && w[1] != "0" && w[1] != "false") return "usage: hide [on|off]";
        std::string detail;
        bool ok = PatchSetHide(on, &detail);
        return (ok ? "" : "hide unchanged: ") + detail;
    } else if (c == "invite") {
        if (!NetIsHosting() || !ServerSteamId()) return "Server is not hosting yet.";
        o << Fmt("Share via Steam chat: %s\nJoin ID: %llu\n", Cfg().name.c_str(), ServerSteamId());
        o << (NativeSteamRequested() ? "Enter the ID in Dirt Town's Join field (no client DLL); not a Steam lobby invitation." : "This compatibility server requires the matching client mod.");
    } else if (c == "json") {
        // One reply for the web manager: status, players and patches.
        const auto& cfg = Cfg();
        o << "{\"name\":\"" << JsonEscape(cfg.name) << "\",\"server_id\":\"" << ServerSteamId()
          << "\",\"endpoint\":\"" << JsonEscape(FormatEndpoint(cfg.publicEndpoint)) << "\",\"hosting\":"
          << (NetIsHosting() ? "true" : "false") << ",\"players_connected\":" << NetPlayerCount()
          << ",\"cap\":" << CurrentCap() << ",\"site\":\"" << JsonEscape(QuerySite()) << "\",\"host\":\""
          << JsonEscape(DirectHostState()) << "\",\"autohost\":\"" << JsonEscape(AutohostState())
          << "\",\"hide\":" << (HideApplied() ? "true" : "false") << ",\"uptime_s\":" << Fmt("%.0f", NowS())
          << ",\"stop_pending\":" << (StopPending() ? "true" : "false") << ",\"motd\":\"" << JsonEscape(cfg.motd)
          << "\",\"version\":\"" << JsonEscape(kShimVersion) << "\",\"build_id\":" << cfg.buildId << ",\"players\":[";
        auto rows = NetPlayers();
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto& r = rows[i];
            o << (i ? "," : "") << "{\"index\":" << i << ",\"conn\":" << r.conn << ",\"steam_id\":\"" << r.steamId
              << "\",\"name\":\"" << JsonEscape(r.name) << "\",\"address\":\"" << JsonEscape(r.address)
              << "\",\"state\":\"" << StateName(r.state) << "\",\"ping_ms\":" << r.pingMs
              << ",\"quality\":" << Fmt("%.2f", r.quality) << ",\"connected_s\":" << Fmt("%.0f", r.connectedS)
              << ",\"mod\":\"" << JsonEscape(r.modVersion) << "\"}";
        }
        o << "],\"patches\":[";
        auto st = PatchesStatus();
        for (std::size_t i = 0; i < st.size(); ++i)
            o << (i ? "," : "") << "{\"name\":\"" << JsonEscape(st[i].name) << "\",\"applied\":"
              << (st[i].applied ? "true" : "false") << ",\"detail\":\"" << JsonEscape(st[i].detail) << "\"}";
        o << "]}";
    } else if (c == "patches") {
        auto st = PatchesStatus();
        for (std::size_t i = 0; i < st.size(); ++i)
            o << (i ? "\n" : "") << Fmt("%-16s %-8s %s", st[i].name.c_str(), st[i].applied ? "applied" : "off", st[i].detail.c_str());
    } else if (c == "map") {
        return MapCommand(w.size() > 1 ? w[1] : "");
    } else if (c == "save") {
        return "save is not available yet: the game's save routine is still unmapped (docs/re-ledger.md Q5)";
    } else if (c == "stop") {
        int secs = w.size() > 1 ? std::atoi(w[1].c_str()) : 0;
        std::string reason = RestAfter(line, 2);
        RequestStop(secs < 0 ? 0 : secs, reason.empty() ? "the server is restarting" : reason);
        return Fmt("stopping in %d s", secs);
    } else {
        return "unknown command '" + c + "'; try help";
    }
    return o.str();
}

void StdinLoop() {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    std::string buf;
    char chunk[512];
    DWORD n;
    while (g_running && ReadFile(in, chunk, sizeof chunk, &n, nullptr) && n > 0) {
        buf.append(chunk, n);
        std::size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) Enqueue({line, nullptr});
        }
    }
}

bool SendAll(SOCKET s, const std::string& data) {
    std::size_t off = 0;
    while (off < data.size()) {
        int n = send(s, data.data() + off, int(data.size() - off), 0);
        if (n <= 0) return false;
        off += std::size_t(n);
    }
    return true;
}

void ServeClient(SOCKET s) {
    bool authed = Cfg().controlPassword.empty();
    std::string buf;
    char chunk[512];
    for (;;) {
        int n = recv(s, chunk, sizeof chunk, 0);
        if (n <= 0) break;
        buf.append(chunk, std::size_t(n));
        std::size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string out;
            if (!authed) {
                authed = line == "auth " + Cfg().controlPassword;
                out = authed ? "ok" : "auth required";
            } else if (line == "quit") {
                closesocket(s);
                return;
            } else if (line == "kill") {
                // Runs on this thread, so it works even when the game's main loop is stuck.
                DT_WARN("console: kill requested; ending the process without saving");
                SendAll(s, "killing\n.\n");
                log::Close();
                TerminateProcess(GetCurrentProcess(), 1);
            } else {
                auto r = std::make_shared<Reply>();
                Enqueue({line, r});
                std::unique_lock lk(r->mu);
                if (!r->cv.wait_for(lk, std::chrono::seconds(10), [&] { return r->done; }))
                    out = "timed out: the game's main loop did not run the command (is it stuck loading?)";
                else out = r->text;
            }
            if (!SendAll(s, out + (out.empty() ? "" : "\n") + ".\n")) {
                closesocket(s);
                return;
            }
        }
    }
    closesocket(s);
}

void TcpLoop() {
    while (g_running) {
        SOCKET c = accept(g_listen, nullptr, nullptr);
        if (c == INVALID_SOCKET) break;
        std::thread(ServeClient, c).detach();
    }
}

}  // namespace

void ConsoleStart() {
    g_running = true;
    const auto& cfg = Cfg();
    if (cfg.controlPort > 0) {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(u_short(cfg.controlPort));
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(g_listen, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && listen(g_listen, 4) == 0) {
            g_tcpThread = std::thread(TcpLoop);
            DT_INFO("console: listening on 127.0.0.1:%d", cfg.controlPort);
        } else {
            DT_ERROR("console: cannot listen on 127.0.0.1:%d (error %d)", cfg.controlPort, WSAGetLastError());
            closesocket(g_listen);
            g_listen = INVALID_SOCKET;
        }
    }
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD type = in && in != INVALID_HANDLE_VALUE ? GetFileType(in) : FILE_TYPE_UNKNOWN;
    if (cfg.stdinConsole && (type == FILE_TYPE_PIPE || type == FILE_TYPE_CHAR)) {
        g_stdinThread = std::thread(StdinLoop);
        g_stdinThread.detach();  // a blocking read cannot be cancelled portably under Wine
        DT_INFO("console: reading commands from stdin");
    }
}

void ConsoleStop() {
    g_running = false;
    if (g_listen != INVALID_SOCKET) {
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
    }
    if (g_tcpThread.joinable()) g_tcpThread.join();
}

void ConsolePump() {
    std::deque<Cmd> batch;
    {
        std::lock_guard lk(g_mu);
        batch.swap(g_queue);
    }
    for (auto& cmd : batch) {
        if (cmd.line != "json") DT_INFO("console> %s", cmd.line.c_str());  // the web manager polls json
        std::string out = Execute(cmd.line);
        if (cmd.reply) {
            std::lock_guard lk(cmd.reply->mu);
            cmd.reply->text = out;
            cmd.reply->done = true;
            cmd.reply->cv.notify_all();
        } else if (!out.empty()) {
            std::istringstream in(out);
            std::string l;
            while (std::getline(in, l)) DT_INFO("%s", l.c_str());
        }
    }
}

}  // namespace dt::srv
