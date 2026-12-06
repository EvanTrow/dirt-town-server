#include "sidechannel.h"

#include <cstring>

namespace dt::sc {

static constexpr std::uint8_t kMagic[6] = {0xDF, 0x7E, 'D', 'T', 'S', 'C'};
static constexpr std::size_t kHeader = 8;  // magic, version, type
static constexpr std::size_t kMaxField = 4000;

std::vector<std::uint8_t> Encode(const Frame& f) {
    std::vector<std::uint8_t> out(kMagic, kMagic + 6);
    out.push_back(kVersion);
    out.push_back(std::uint8_t(f.type));
    for (const auto& s : f.fields) {
        std::size_t n = s.size() > kMaxField ? kMaxField : s.size();
        out.push_back(std::uint8_t(n & 0xFF));
        out.push_back(std::uint8_t(n >> 8));
        out.insert(out.end(), s.begin(), s.begin() + n);
    }
    return out;
}

bool IsFrame(const void* data, std::size_t size) {
    return data && size >= kHeader && std::memcmp(data, kMagic, 6) == 0;
}

std::optional<Frame> Decode(const void* data, std::size_t size) {
    if (!IsFrame(data, size)) return std::nullopt;
    auto p = static_cast<const std::uint8_t*>(data);
    if (p[6] != kVersion) return std::nullopt;
    Frame f;
    f.type = Type(p[7]);
    std::size_t i = kHeader;
    while (i < size) {
        if (size - i < 2) return std::nullopt;
        std::size_t n = p[i] | (std::size_t(p[i + 1]) << 8);
        i += 2;
        if (n > size - i) return std::nullopt;
        f.fields.emplace_back(reinterpret_cast<const char*>(p + i), n);
        i += n;
    }
    return f;
}

}  // namespace dt::sc
