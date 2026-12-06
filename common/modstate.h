// The mods the Dirt Town Mod Manager (nexusmods.com/dirttown/mods/54) merged into a game folder.
//
// The manager keeps <game dir>\_ModCache\mod_manager_state.json, {"order": [...], "enabled": [...]},
// with the names of its mod folders, and rewrites data.pack (and, for vehicle mods, dirttown.exe)
// from the enabled ones. The server reports its list in the info answer and the in-game browser
// compares it with the player's own, to say which mods to turn on or off before joining.
#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace dt {

// <gameDir>_ModCache\mod_manager_state.json; gameDir ends with a separator.
std::string ModStatePath(const std::string& gameDir);

// The "enabled" names, in the manager's order; nullopt if the text is not such a file.
std::optional<std::vector<std::string>> ParseEnabledMods(const std::string& json);

// The enabled mods of a game folder; nullopt if the manager has not been used there.
std::optional<std::vector<std::string>> ReadEnabledMods(const std::string& gameDir);

// Names joined with '|' (which Windows forbids in folder names), whole names only, the result at
// most maxBytes long. *included gets how many fit.
std::string JoinMods(const std::vector<std::string>& mods, std::size_t maxBytes, std::size_t* included = nullptr);
std::vector<std::string> SplitMods(const std::string& joined);

}  // namespace dt
