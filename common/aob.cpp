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

}  // namespace dt::aob
