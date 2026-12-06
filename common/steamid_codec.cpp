#include "steamid_codec.h"

#include <charconv>
#include <cstdio>

namespace dt {

static constexpr std::uint64_t kUniversePublic = 1;
static constexpr std::uint64_t kTypeGameServer = 3;

std::uint64_t EncodeId(IdKind kind, Endpoint ep) {
    return (kUniversePublic << 56) | (kTypeGameServer << 52) | (std::uint64_t(kind) << 48) |
           (std::uint64_t(ep.port) << 32) | std::uint64_t(ep.ip);
}

std::optional<Endpoint> DecodeId(std::uint64_t id, IdKind kind) {
    if ((id >> 56) != kUniversePublic) return std::nullopt;
    if (((id >> 52) & 0xF) != kTypeGameServer) return std::nullopt;
    if (((id >> 48) & 0xF) != std::uint64_t(kind)) return std::nullopt;
    Endpoint ep;
    ep.port = std::uint16_t(id >> 32);
    ep.ip = std::uint32_t(id);
    if (ep.ip == 0 || ep.port == 0) return std::nullopt;
    return ep;
}

std::string FormatEndpoint(Endpoint ep) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%u.%u.%u.%u:%u", ep.ip >> 24, (ep.ip >> 16) & 255, (ep.ip >> 8) & 255,
                  ep.ip & 255, ep.port);
    return buf;
}

std::optional<Endpoint> ParseEndpoint(const std::string& text, std::uint16_t defaultPort) {
    unsigned a, b, c, d, port = defaultPort;
    char tail = 0;
    int n = std::sscanf(text.c_str(), "%u.%u.%u.%u:%u%c", &a, &b, &c, &d, &port, &tail);
    if (n == 4) port = defaultPort;
    else if (n != 5) return std::nullopt;
    if (a > 255 || b > 255 || c > 255 || d > 255 || port == 0 || port > 65535) return std::nullopt;
    Endpoint ep{(a << 24) | (b << 16) | (c << 8) | d, std::uint16_t(port)};
    if (ep.ip == 0) return std::nullopt;
    return ep;
}

std::optional<Endpoint> ParseServerRef(const std::string& text, std::uint16_t defaultPort) {
    if (text.find('.') != std::string::npos) return ParseEndpoint(text, defaultPort);
    std::uint64_t id = 0;
    auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), id);
    if (ec != std::errc() || p != text.data() + text.size()) return std::nullopt;
    return DecodeId(id, IdKind::Server);
}

}  // namespace dt
