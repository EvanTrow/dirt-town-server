#pragma once
#include <cstdint>
#include <optional>
#include <string_view>

namespace dt {
// Accept exactly one opaque token, with optional surrounding line whitespace.
// Never include the contents in errors or logging.
inline std::optional<std::string_view> ParseGameServerToken(std::string_view s) {
    constexpr auto whitespace = " \t\r\n";
    const auto first = s.find_first_not_of(whitespace);
    if (first == s.npos) return std::nullopt;
    s = s.substr(first, s.find_last_not_of(whitespace) - first + 1);
    if (s.size() > 256) return std::nullopt;
    for (unsigned char c : s) if (c < 33 || c > 126) return std::nullopt;
    return s;
}

inline bool ValidGameServerIdentity(std::uint64_t id, bool tokenLogin) {
    // Steam EAccountType: GameServer=3, AnonGameServer=4.
    return id != 0 && ((id >> 52) & 15) == (tokenLogin ? 3u : 4u);
}
}
