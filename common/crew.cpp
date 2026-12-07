#include "crew.h"

#include <cstring>

#include "aob.h"

namespace dt::crew {

namespace {
constexpr const char* kSellSig =
    "48 8B 89 ?? ?? ?? ?? 49 89 D4 44 89 CF 48 8B 83 ?? ?? ?? ?? 4C 89 84 24 ?? ?? ?? ?? "
    "49 B8 CD CC CC CC CC CC CC CC BA 01 00 00 00 C4 C1 7B 10 44 24 ?? "
    "48 29 C8 48 C1 F8 03 49 0F AF C0 48 39 8B ?? ?? ?? ?? 4C 8D 83 ?? ?? ?? ?? "
    "0F 45 D0 41 89 54 24 ?? E8";
constexpr int kBeginDisp = 3;
constexpr int kEndDisp = 16;
constexpr int kCmov = 75;
constexpr int kSaleCrew = 82;
}  // namespace

std::optional<SellSite> FindSellSite(std::string* why) {
    auto pat = aob::ParsePattern(kSellSig);
    auto hits = aob::FindAll(aob::ModuleSection(nullptr, ".text"), *pat, 4);
    if (hits.size() != 1) {
        *why = "the sell function's signature matched " + std::to_string(hits.size()) + " time(s)";
        return std::nullopt;
    }
    SellSite s;
    std::uint8_t* at = hits[0];
    std::memcpy(&s.listBegin, at + kBeginDisp, 4);
    std::memcpy(&s.listEnd, at + kEndDisp, 4);
    s.cmov = at + kCmov;
    s.saleCrew = at[kSaleCrew];
    return s;
}

}  // namespace dt::crew
