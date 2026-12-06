// A fast 64-bit fingerprint of a file's contents.
//
// The server reports the fingerprint of its data.pack in its info answer, and the client mod
// compares it with its own. Mod managers (such as the Dirt Town Mod Manager) merge mods into
// data.pack, and the game refuses a join when the two sides' data differ, so a different
// fingerprint means "this server runs other mods than you". It is not a cryptographic hash.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace dt {

// Hash of a byte range, the same function HashFile applies to a whole file.
std::uint64_t HashBytes(const void* data, std::size_t size);
// Hash of the file's contents; nullopt if it cannot be read.
std::optional<std::uint64_t> HashFile(const std::string& path);
// 16 lowercase hex digits.
std::string HashHex(std::uint64_t h);

}  // namespace dt
