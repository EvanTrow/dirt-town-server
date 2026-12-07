// Array-of-bytes signatures and verified byte patches against the game executable.
//
// Every patch names a signature that must match exactly once in the exe's .text section. When a
// game update moves or changes the code, the scan fails and the patch reports itself as missing
// together with the game's build ID instead of writing to the wrong place.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace dt::aob {

struct Pattern {
    std::vector<std::uint8_t> bytes;
    std::vector<bool> mask;  // true = must match
};

// "48 8D ?? 24 ..." ; "?" and "??" are wildcards.
std::optional<Pattern> ParsePattern(const std::string& text);

struct Region {
    std::uint8_t* base = nullptr;
    std::size_t size = 0;
};

// The named section of a loaded module (default: the process exe).
Region ModuleSection(void* module, const char* sectionName);

// All match addresses, at most maxMatches.
std::vector<std::uint8_t*> FindAll(Region r, const Pattern& p, std::size_t maxMatches = 8);

// Writes bytes into code, flipping page protection and flushing the instruction cache.
bool WriteCode(void* where, const void* bytes, std::size_t n);

// A fresh executable page within rel32 reach (about 1.5 GB) of `nearTo`, for a jmp-out stub.
// Null when none is free.
std::uint8_t* AllocNear(void* nearTo);

// The function in the exe that names a string: finds the NUL-terminated `text` in .rdata, then a
// `lea r64,[rip+disp]` in .text that loads it, then that instruction's function start from the
// exe's unwind table (.pdata). Finds code by the strings it logs, e.g. SDL's "SDL_Foo_REAL".
// Null when the string, the reference or the unwind entry is missing, or the reference is not
// unique (all references must sit in one function).
void* FunctionNamingString(const char* text);

}  // namespace dt::aob
