#include "aob.h"

#include <windows.h>

#include <cctype>
#include <cstring>
#include <sstream>

namespace dt::aob {

std::optional<Pattern> ParsePattern(const std::string& text) {
    Pattern p;
    std::istringstream in(text);
    std::string tok;
    while (in >> tok) {
        if (tok == "?" || tok == "??") {
            p.bytes.push_back(0);
            p.mask.push_back(false);
            continue;
        }
        if (tok.size() != 2 || !std::isxdigit((unsigned char)tok[0]) || !std::isxdigit((unsigned char)tok[1]))
            return std::nullopt;
        p.bytes.push_back(std::uint8_t(std::strtoul(tok.c_str(), nullptr, 16)));
        p.mask.push_back(true);
    }
    if (p.bytes.empty() || !p.mask.front()) return std::nullopt;
    return p;
}

Region ModuleSection(void* module, const char* sectionName) {
    if (!module) module = GetModuleHandleW(nullptr);
    auto base = static_cast<std::uint8_t*>(module);
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        char name[9] = {};
        std::memcpy(name, sec->Name, 8);
        if (std::strcmp(name, sectionName) == 0) return {base + sec->VirtualAddress, sec->Misc.VirtualSize};
    }
    return {};
}

std::vector<std::uint8_t*> FindAll(Region r, const Pattern& p, std::size_t maxMatches) {
    std::vector<std::uint8_t*> out;
    const std::size_t n = p.bytes.size();
    if (!r.base || r.size < n) return out;
    const std::uint8_t first = p.bytes[0];
    const std::uint8_t* end = r.base + r.size - n;
    for (const std::uint8_t* s = r.base; s <= end; ++s) {
        s = static_cast<const std::uint8_t*>(std::memchr(s, first, std::size_t(end - s) + 1));
        if (!s) break;
        bool ok = true;
        for (std::size_t k = 1; k < n; ++k)
            if (p.mask[k] && s[k] != p.bytes[k]) {
                ok = false;
                break;
            }
        if (ok) {
            out.push_back(const_cast<std::uint8_t*>(s));
            if (out.size() >= maxMatches) break;
        }
    }
    return out;
}

bool WriteCode(void* where, const void* bytes, std::size_t n) {
    DWORD old;
    if (!VirtualProtect(where, n, PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(where, bytes, n);
    VirtualProtect(where, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), where, n);
    return true;
}

std::uint8_t* AllocNear(void* nearTo) {
    auto base = reinterpret_cast<std::uintptr_t>(nearTo) & ~std::uintptr_t(0xFFFF);
    for (std::uintptr_t step = 1; step < 0x6000; ++step)
        for (int dir : {-1, 1}) {
            std::uintptr_t a = base + std::uintptr_t(dir) * step * 0x10000;
            if (auto* mem = static_cast<std::uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(a), 4096,
                                                                     MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)))
                return mem;
        }
    return nullptr;
}

void* FunctionNamingString(const char* text) {
    Region rdata = ModuleSection(nullptr, ".rdata");
    Region code = ModuleSection(nullptr, ".text");
    if (!rdata.base || !code.base) return nullptr;
    const std::size_t len = std::strlen(text) + 1;  // with the NUL
    const std::uint8_t* str = nullptr;
    for (const std::uint8_t* s = rdata.base; s + len <= rdata.base + rdata.size; ++s) {
        s = static_cast<const std::uint8_t*>(std::memchr(s, text[0], std::size_t(rdata.base + rdata.size - s)));
        if (!s || s + len > rdata.base + rdata.size) break;
        if (std::memcmp(s, text, len) == 0 && (s == rdata.base || s[-1] == 0)) {
            if (str) return nullptr;  // two copies: ambiguous
            str = s;
        }
    }
    if (!str) return nullptr;
    DWORD64 imageBase = 0;
    void* found = nullptr;
    for (std::uint8_t* p = code.base + 3; p + 4 <= code.base + code.size; ++p) {
        // REX.W(+R) 8D modrm(mod=00, rm=101) disp32
        if (p[-2] != 0x8D || (p[-3] != 0x48 && p[-3] != 0x4C) || (p[-1] & 0xC7) != 0x05) continue;
        std::int32_t disp;
        std::memcpy(&disp, p, 4);
        if (p + 4 + disp != str) continue;
        auto* fn = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(p), &imageBase, nullptr);
        if (!fn) return nullptr;
        void* start = reinterpret_cast<std::uint8_t*>(imageBase) + fn->BeginAddress;
        if (found && found != start) return nullptr;
        found = start;
    }
    return found;
}

}  // namespace dt::aob
