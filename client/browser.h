// The in-game server browser: a panel the mod draws over the game window, opened and closed
// with a key (F7 by default). It lists the saved servers with their name, site, players, ping
// and whether their game data matches yours, and joins one through the game's own join path:
// the mod hands the game the Steam "join game" request it already accepts at the main menu
// (RE ledger Q8), so no game code is patched and nothing else is launched.
#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace dt::client {

struct BrowserConfig {
    bool enabled = true;
    unsigned key = 0x76;     // virtual-key code, VK_F7
    std::string keyName = "F7";
    double scale = 1.0;      // on top of the automatic DPI and window-size scale
    bool toasts = true;      // may show toasts (joining, join not started)
    std::string listPath;    // the saved server list; empty = %APPDATA%\Dirt Town\dtservers.toml
    std::string gameDir;     // the game folder, with a trailing slash (fallback for the list)
    std::string dataPack;    // this install's data.pack, fingerprinted to compare mods
};

void BrowserStart(const BrowserConfig& cfg);
void BrowserStop();

// For dtclient's hooks.
// The import hooks that hand the game a join request are in place.
void BrowserSetJoinHook(bool installed);
// A join the player asked for, taken once by the Steam dispatch hook.
std::optional<std::uint64_t> TakeJoinRequest();
// The game dialed a dtserver (ConnectP2P), or a dtserver connection ended.
void BrowserNoteDial(std::uint64_t serverId);
void BrowserSetConnectedCount(int n);

}  // namespace dt::client
