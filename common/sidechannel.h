// Side channel shared by dtserver and dtclient.
//
// The game has no chat message kind, so the shim and the mod talk inside the game's own
// connection. A side-channel frame starts with an 8-byte magic that the game's deflated,
// fragmented frames never start with in practice. Each side strips these frames in
// ReceiveMessagesOnConnection before the game sees them.
//
// The server sends side-channel frames only to a connection that has sent it a Hello, so a
// player without the mod never receives a frame its game cannot parse.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dt::sc {

constexpr std::uint8_t kVersion = 1;

enum class Type : std::uint8_t {
    Hello = 1,     // client -> server: [persona name, mod version]
    Welcome = 2,   // server -> client: [server name, motd, "1" when the server is not crew]
    Say = 3,       // server -> client: [text]
    Kick = 4,      // server -> client: [reason]
    Shutdown = 5,  // server -> client: [seconds, text]
    Chat = 6,      // client -> server: [text]; server -> client: [sender, text]
};

struct Frame {
    Type type{};
    std::vector<std::string> fields;
};

std::vector<std::uint8_t> Encode(const Frame& f);
bool IsFrame(const void* data, std::size_t size);
std::optional<Frame> Decode(const void* data, std::size_t size);

}  // namespace dt::sc
