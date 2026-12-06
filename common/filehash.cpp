#include "filehash.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace dt {

namespace {

constexpr std::uint64_t kSeed = 0x9E3779B97F4A7C15ull;
constexpr std::uint64_t kMul1 = 0x87C37B91114253D5ull;
constexpr std::uint64_t kMul2 = 0x4CF5AD432745937Full;

inline std::uint64_t Rotl(std::uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }

struct Hasher {
    std::uint64_t h = kSeed;
    std::uint64_t total = 0;
    std::uint8_t tail[8] = {};
    std::size_t tailLen = 0;

    void Word(std::uint64_t w) {
        h ^= Rotl(w * kMul1, 31) * kMul2;
        h = Rotl(h, 27) * 5 + 0x52DCE729;
    }
    void Add(const std::uint8_t* p, std::size_t n) {
        total += n;
        while (n && tailLen) {  // finish a partial word left by the previous call
            tail[tailLen++] = *p++;
            --n;
            if (tailLen == 8) {
                std::uint64_t w;
                std::memcpy(&w, tail, 8);
                Word(w);
                tailLen = 0;
            }
        }
        for (; n >= 8; p += 8, n -= 8) {
            std::uint64_t w;
            std::memcpy(&w, p, 8);
            Word(w);
        }
        std::memcpy(tail, p, n);
        tailLen = n;
    }
    std::uint64_t Finish() {
        if (tailLen) {
            std::uint64_t w = 0;
            std::memcpy(&w, tail, tailLen);
            Word(w);
        }
        std::uint64_t x = h ^ total;
        x ^= x >> 33;
        x *= 0xFF51AFD7ED558CCDull;
        x ^= x >> 33;
        x *= 0xC4CEB9FE1A85EC53ull;
        x ^= x >> 33;
        return x;
    }
};

}  // namespace

std::uint64_t HashBytes(const void* data, std::size_t size) {
    Hasher hs;
    hs.Add(static_cast<const std::uint8_t*>(data), size);
    return hs.Finish();
}

std::optional<std::uint64_t> HashFile(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return std::nullopt;
    Hasher hs;
    std::vector<std::uint8_t> buf(1 << 20);
    std::size_t n;
    while ((n = std::fread(buf.data(), 1, buf.size(), f)) > 0) hs.Add(buf.data(), n);
    bool bad = std::ferror(f) != 0;
    std::fclose(f);
    if (bad) return std::nullopt;
    return hs.Finish();
}

std::string HashHex(std::uint64_t h) {
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(h));
    return b;
}

}  // namespace dt
