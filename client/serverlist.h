// The in-game browser's saved servers and their info-port queries (protocol in
// common/info_proto.h).
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../common/steamid_codec.h"

namespace dt::client {

constexpr std::uint16_t kDefaultGamePort = 27015;

struct ServerEntry {
    // saved
    std::string label;    // the name the player gave it, if any
    std::string address;  // host:port of the game port
    int infoPort = 0;     // 0 = game port + 1
    // live, from the last query
    std::optional<Endpoint> ep;
    std::string name, site, data;  // data: the server's data.pack fingerprint, empty if it sends none
    // The Dirt Town Mod Manager mods the server runs, when it reports them (modCount >= 0).
    // mods may hold fewer than modCount names when they did not all fit in the answer.
    std::vector<std::string> mods;
    int modCount = -1;
    std::string status = "not asked yet";
    bool answered = false, hosting = false;
    int players = -1, cap = -1, pingMs = -1;
};

// "host:port", "host", "a.b.c.d[:port]" or a 17-digit server ID -> endpoint. Resolves names with
// DNS, so it may block.
std::optional<Endpoint> ResolveAddress(const std::string& address);

// The list file: [[server]] tables with name, address and info_port.
std::vector<ServerEntry> LoadServers(const std::string& path);
bool SaveServers(const std::string& path, const std::vector<ServerEntry>& servers);

// Asks every server's info port at once and fills in the live fields. Blocks for up to
// timeoutMs; call it off the UI thread.
void QueryServers(std::vector<ServerEntry>& servers, int timeoutMs = 1500);

// A string or bare value from a flat JSON object; empty if absent.
std::string JsonField(const std::string& json, const char* key);

}  // namespace dt::client
