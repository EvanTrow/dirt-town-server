// Click-through text toasts drawn in a topmost layered window over the game. They stand in for
// an in-game panel until the game's ImGui functions are mapped (RE ledger Q8). They show over
// windowed and borderless-fullscreen play.
#pragma once
#include <string>

namespace dt::client {

void ToastStart();
void ToastStop();
void Toast(const std::string& text, double seconds = 8.0);

}  // namespace dt::client
