#include "asphalt_patch.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "aob.h"
#include "log.h"

namespace dt::asphalt {

namespace {

bool EndsWithInsensitive(std::string_view s, std::string_view suffix) {
    if (s.size() < suffix.size()) return false;
    std::size_t off = s.size() - suffix.size();
    for (std::size_t i = 0; i < suffix.size(); ++i) {
        char a = s[off + i];
        char b = suffix[i];
        if (a == '\\') a = '/';
        if (a >= 'A' && a <= 'Z') a = char(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = char(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

constexpr const char* kWorkableAsphaltBlock = R"TOML([[material]]
name = "asphalt"
repose_deg = 28.0
slide_deg = 17.0
cohesion = 0.05
clod = 0.0
rate = 1.0
bulk_density = 800
price = 120
bearing = 5000000
bearing_top = 0.7
bearing_top_packed = 1.0
bearing_full_m = 0.1
bearing_gain = 400000
loose_bearing = 0.05
bearing_power = 3
cut = 3000000
loose_cut = 0.02
cut_power = 3
wet_bearing = 0.95
swell = 0.70
shear_friction = 1.6
shear_friction_wet = 1.4
shear_friction_keyed = 0.7
shear_depth = 0.01
shear_packed = 0.02
tensile = 150000
compact_pressure = 40000
pack_max_vibrated = 1.0
infiltration = 0.00001
fertile = false
grain_friction = 0.42
grain_friction_dynamic = 0.30
grain_rolling = 0.30
grain_restitution = 0.02
grain_cohesion = 0.0
shape = 1.0
spread = 0.66
vary = 0.0
round = 0.0
color = [0.36, 0.35, 0.34]
shade = [0.19, 0.20, 0.23]
light = [0.49, 0.48, 0.46]
shine = 0.8
)TOML";

constexpr const char* kScreenerSplits = R"TOML([screen.split.gravel]
overs = "asphalt"
fines = "asphalt"
overs_share = 0.5

[screen.split.moraine])TOML";

// GCC/libstdc++ std::string_view layout on Windows x64: { size_t len; const char* ptr; }
struct GccStringView {
    std::size_t len;
    const char* ptr;
};
static_assert(sizeof(GccStringView) == 16);

using TomlParseFn = void* (*)(void* outTable, const GccStringView* text, const GccStringView* path);
TomlParseFn g_origParse = nullptr;

void* HookedTomlParse(void* outTable, const GccStringView* text, const GccStringView* path) {
    if (text && text->ptr && text->len > 0 && path && path->ptr && path->len > 0) {
        std::string_view pathSv(path->ptr, path->len);
        std::string_view textSv(text->ptr, text->len);
        if (auto patched = PatchTomlText(pathSv, textSv)) {
            DT_INFO("asphalt: patched %.*s in memory (%zu -> %zu bytes)",
                    int(pathSv.size()), pathSv.data(), textSv.size(), patched->size());
            GccStringView patchedSv{patched->size(), patched->data()};
            return g_origParse(outTable, &patchedSv, path);
        }
    }
    return g_origParse(outTable, text, path);
}

void ReplaceKeyInBlock(std::string& out, std::size_t blockStart, std::size_t& blockEnd,
                       std::string_view keyPrefix, std::string_view newLine) {
    std::size_t pos = out.find(keyPrefix, blockStart);
    if (pos == std::string::npos || pos >= blockEnd) return;
    std::size_t lineEnd = out.find('\n', pos + 1);
    if (lineEnd == std::string::npos || lineEnd > blockEnd) lineEnd = blockEnd;
    std::size_t oldLen = lineEnd - pos;
    if (oldLen > 0 && out[pos + oldLen - 1] == '\r') --oldLen;
    out.replace(pos, oldLen, newLine);
    blockEnd = blockEnd - oldLen + newLine.size();
}

void BoostMaterialYield(std::string& out, std::string_view matName,
                        std::string_view newSwell, std::string_view newBulkDensity) {
    std::string needleLf = std::string("[[material]]\nname = \"") + std::string(matName) + "\"";
    std::string needleCrlf = std::string("[[material]]\r\nname = \"") + std::string(matName) + "\"";
    std::size_t pos = out.find(needleLf);
    if (pos == std::string::npos) pos = out.find(needleCrlf);
    if (pos == std::string::npos) return;
    std::size_t end = out.find("\n[[material]]", pos + 12);
    if (end == std::string::npos) end = out.size();
    ReplaceKeyInBlock(out, pos, end, "\nswell = ", std::string("\nswell = ") + std::string(newSwell));
    ReplaceKeyInBlock(out, pos, end, "\nbulk_density = ", std::string("\nbulk_density = ") + std::string(newBulkDensity));
}

}  // namespace

std::optional<std::string> PatchTomlText(std::string_view path, std::string_view text) {
    if (EndsWithInsensitive(path, "materials/materials.toml")) {
        std::string out(text);
        // Normalize CRLF -> LF for reliable matching
        std::size_t pos = out.find("[[material]]\nname = \"asphalt\"");
        if (pos == std::string::npos) {
            pos = out.find("[[material]]\r\nname = \"asphalt\"");
        }
        if (pos == std::string::npos) return std::nullopt;
        // Replace up to the next [[material]] header (or end of file)
        std::size_t next = out.find("\n[[material]]", pos + 12);
        if (next == std::string::npos) {
            out.replace(pos, out.size() - pos, kWorkableAsphaltBlock);
        } else {
            out.replace(pos, next - pos + 1, std::string(kWorkableAsphaltBlock) + "\n");
        }
        // Also boost gravel (Kies) yield so road base & paving loads go much further!
        BoostMaterialYield(out, "gravel", "0.55", "950");
        return out;
    }

    if (EndsWithInsensitive(path, "machines/screener.toml")) {
        std::string out(text);
        bool changed = false;
        if (auto p = out.find("[screen.split.moraine]"); p != std::string::npos) {
            out.replace(p, std::strlen("[screen.split.moraine]"), kScreenerSplits);
            changed = true;
        }
        auto replaceOnce = [&](const char* from, const char* to) {
            if (auto p = out.find(from); p != std::string::npos) {
                out.replace(p, std::strlen(from), to);
                changed = true;
            }
        };
        replaceOnce("overs_s = 6", "overs_s = 2");
        replaceOnce("fines_s = 2.5", "fines_s = 1.0");
        replaceOnce("mix_s = 10", "mix_s = 4");
        replaceOnce("draw_lps = 120", "draw_lps = 360");
        if (changed) return out;
        return std::nullopt;
    }

    return std::nullopt;
}

bool Install() {
    if (g_origParse) return true;

    auto text = dt::aob::ModuleSection(nullptr, ".text");
    if (!text.base || text.size < 0x1000) {
        DT_WARN("asphalt: could not locate .text section");
        return false;
    }

    // Unique prologue of toml::parse_file(out_table, const std::string& path) in dirttown.exe.
    // Verified against Build 27366926 (1 unique match in .text); inner `call toml::parse` sits at +0x71.
    auto pat = dt::aob::ParsePattern(
        "57 56 53 48 81 EC 90 00 00 00 48 89 D3 48 89 CE 48 8D BC 24 80 00 00 00");
    if (!pat) return false;
    auto hits = dt::aob::FindAll(text, *pat, 4);
    if (hits.size() != 1) {
        DT_WARN("asphalt: toml::parse_file signature matched %zu times (expected 1); patch disabled",
                hits.size());
        return false;
    }

    std::uint8_t* parseFileFn = hits[0];
    std::uint8_t* callSite = parseFileFn + 0x71;
    if (callSite + 5 > text.base + text.size || callSite[0] != 0xE8) {
        DT_WARN("asphalt: expected E8 call at parse_file+0x71 (got 0x%02X); patch disabled",
                callSite[0]);
        return false;
    }

    std::int32_t rel = 0;
    std::memcpy(&rel, callSite + 1, 4);
    std::uint8_t* parseTarget = callSite + 5 + rel;
    if (parseTarget < text.base || parseTarget >= text.base + text.size) {
        DT_WARN("asphalt: resolved toml::parse target out of .text bounds");
        return false;
    }

    // Allocate a near trampoline stub: `mov rax, &HookedTomlParse; jmp rax` (12 bytes).
    std::uint8_t* stub = dt::aob::AllocNear(parseTarget);
    if (!stub) {
        DT_WARN("asphalt: AllocNear failed; patch disabled");
        return false;
    }
    std::uint8_t code[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    std::uint64_t hookAddr = reinterpret_cast<std::uint64_t>(&HookedTomlParse);
    std::memcpy(code + 2, &hookAddr, 8);
    if (!dt::aob::WriteCode(stub, code, sizeof(code))) {
        DT_WARN("asphalt: failed to write trampoline stub");
        return false;
    }

    g_origParse = reinterpret_cast<TomlParseFn>(parseTarget);

    // Redirect every E8 rel32 call to `parseTarget` in .text to our near stub.
    int patchedCount = 0;
    const std::size_t limit = text.size - 5;
    for (std::size_t i = 0; i <= limit; ++i) {
        if (text.base[i] != 0xE8) continue;
        std::int32_t curRel = 0;
        std::memcpy(&curRel, text.base + i + 1, 4);
        if (text.base + i + 5 + curRel != parseTarget) continue;

        std::intptr_t newDiff = stub - (text.base + i + 5);
        if (newDiff < INT32_MIN || newDiff > INT32_MAX) continue;
        std::int32_t newRel = static_cast<std::int32_t>(newDiff);
        if (dt::aob::WriteCode(text.base + i + 1, &newRel, 4)) {
            ++patchedCount;
        }
    }

    DT_INFO("asphalt: active! hooked %d toml::parse call sites (materials.toml + screener.toml)",
            patchedCount);
    return patchedCount > 0;
}

}  // namespace dt::asphalt
