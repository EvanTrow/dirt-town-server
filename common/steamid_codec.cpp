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

std::optional<Ipv4Cidr> ParseIpv4Cidr(const std::string& text) {
    auto slash = text.find('/');
    if (slash == std::string::npos) return std::nullopt;
    auto ipPart = text.substr(0, slash);
    auto prefixPart = text.substr(slash + 1);
    if (ipPart.empty() || prefixPart.empty()) return std::nullopt;
    if (ipPart[0] < '0' || ipPart[0] > '9' || prefixPart[0] < '0' || prefixPart[0] > '9') return std::nullopt;
    unsigned a = 0, b = 0, c = 0, d = 0;
    char tail = 0;
    if (std::sscanf(ipPart.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return std::nullopt;
    if (a > 255 || b > 255 || c > 255 || d > 255) return std::nullopt;
    unsigned prefix = 0;
    auto [p, ec] = std::from_chars(prefixPart.data(), prefixPart.data() + prefixPart.size(), prefix);
    if (ec != std::errc() || p != prefixPart.data() + prefixPart.size() || prefix > 32) return std::nullopt;
    std::uint32_t ip = (a << 24) | (b << 16) | (c << 8) | d;
    std::uint32_t mask = (prefix == 0) ? 0u : (~0u << (32u - prefix));
    return Ipv4Cidr{ip & mask, mask};
}

}  // namespace dt
