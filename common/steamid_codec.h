// Server SteamID encoding.
//
// The game's join box and `+connect` accept exactly 17 decimal digits (RE ledger Q3), then dial
// that SteamID with ConnectP2P. A dtserver ID packs the server's IPv4 address and UDP port into a
// SteamID that is 17 digits long and can never belong to a real player:
//
//   bits 56..63 universe = 1 (public)
//   bits 52..55 type     = 3 (game server)
//   bits 48..51 marker   = 0xD (dtserver) or 0xE (a player the server knows only by address)
//   bits 32..47 port
//   bits  0..31 IPv4 address, host byte order
//
// Real game-server IDs use instance 0, so the marker nibble keeps these out of Steam's ID space.
#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace dt {

struct Endpoint {
    std::uint32_t ip = 0;  // host byte order
    std::uint16_t port = 0;
    bool operator==(const Endpoint&) const = default;
};

enum class IdKind : std::uint8_t { Server = 0xD, AddressOnlyPeer = 0xE };

std::uint64_t EncodeId(IdKind kind, Endpoint ep);
std::optional<Endpoint> DecodeId(std::uint64_t id, IdKind kind);
inline bool IsServerId(std::uint64_t id) { return DecodeId(id, IdKind::Server).has_value(); }

std::string FormatEndpoint(Endpoint ep);
// Accepts "a.b.c.d", "a.b.c.d:port". Host names are not resolved here.
std::optional<Endpoint> ParseEndpoint(const std::string& text, std::uint16_t defaultPort);
// Accepts a 17-digit SteamID, a dtserver ID or an "ip:port" and returns the server endpoint.
std::optional<Endpoint> ParseServerRef(const std::string& text, std::uint16_t defaultPort);

struct Ipv4Cidr {
    std::uint32_t network = 0;  // host byte order
    std::uint32_t mask = 0;     // host byte order
    bool Contains(std::uint32_t ip) const { return (ip & mask) == network; }
    bool operator==(const Ipv4Cidr&) const = default;
};

// Accepts strict "a.b.c.d/prefix" with prefix in [0, 32] and no trailing characters.
std::optional<Ipv4Cidr> ParseIpv4Cidr(const std::string& text);

}  // namespace dt
