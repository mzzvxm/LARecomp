#pragma once
//
// Swallows the keys and clicks Steam's desktop layout sends for a directly read Steam Controller
// (steam_echo_core.h has the rule).

namespace larecomp::input {

// Once per frame (input_state.cpp Tick): hooks the window's input and SDL's gamepad events. Cheap afterwards.
void StartSteamEchoFilter();

}  // namespace larecomp::input
