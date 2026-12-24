#pragma once
//
// The screen the game draws into.
//
// The game takes its screen from the video mode the console reports. The SDK makes that mode from `resolution`, else
// from window_width and window_height, else 1280x720. The game then keeps a mode of at most 1280x720's number of
// pixels as it is (1024x768, 800x600) and cuts a larger one down to 1280x720. Our renderer is made for the 1280x720
// screen: on a 1024x768 one the HUD and the menus came out stretched. So the video mode is fixed at 1280x720, and
// `resolution` and the window's size say only how large the window is. A video_mode_width or video_mode_height of
// the player's own, in larecomp.toml or on the command line, still wins.

namespace larecomp::settings {

inline constexpr const char* kGameScreenWidth = "1280";
inline constexpr const char* kGameScreenHeight = "720";

// `def` sets a title default, as LarecompApp's startup code does.
template <typename Def>
void PinGameScreen(Def&& def) {
  def("ui.video_mode_width", kGameScreenWidth);
  def("ui.video_mode_height", kGameScreenHeight);
}

}  // namespace larecomp::settings
