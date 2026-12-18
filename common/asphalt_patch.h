// Optional in-memory asphalt patch for Dirt Town (T26 Road Paver companion).
//
// Patches materials/materials.toml (makes vanilla `asphalt` workable & roller-compactable)
// and machines/screener.toml (converts gravel/roadmix into `asphalt` on both belts, 2x speed)
// purely in memory when the game parses TOML files from data.pack. data.pack is never modified.
#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace dt::asphalt {

// Pure TOML text transform (unit-tested in dt_tests.exe). Returns the patched TOML text when
// `path` matches a target file and the expected block is present; std::nullopt otherwise.
std::optional<std::string> PatchTomlText(std::string_view path, std::string_view text);

// Installs the in-memory toml::parse call-site hook in dirttown.exe.
// Returns true if the signature matched uniquely and at least one call site was hooked.
bool Install();

}  // namespace dt::asphalt
