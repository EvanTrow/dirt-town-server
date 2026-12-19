#pragma once
#include <string>

namespace dt::client {

struct SwitcherConfig {
    bool enabled = true;
    unsigned key = 0x6B;  // VK_ADD (Numpad+)
    std::string keyName = "Numpad+";
    unsigned prevKey = 0x6D;  // VK_SUBTRACT (Numpad-)
    std::string prevKeyName = "Numpad-";
    bool toasts = true;
};

// Installs the in-game Tab / Shift+Tab vehicle switcher hook on the play-frame pump.
// Logs a warning and stays off cleanly if the game build's signatures do not match.
void SwitcherInstall(const SwitcherConfig& cfg);

}  // namespace dt::client
