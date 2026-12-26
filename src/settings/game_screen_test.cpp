// The game's screen stays 1280x720 at every window size. Run with no argument, or with the src folder.
// larecomp_game_screen_test: exit 0 = passed.

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

#include "game_screen.h"

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what);
  }
}

struct Size {
  int width;
  int height;
  bool operator==(const Size&) const = default;
};

// The SDK's video mode (rex::ui::UISystem::GetVideoMode): a video_mode_width or video_mode_height that anything has
// set is used as it is; with both untouched, `resolution` or the window's size stands in.
Size VideoMode(const std::map<std::string, std::string>& set, Size asked) {
  if (!set.count("ui.video_mode_width") && !set.count("ui.video_mode_height")) return asked;
  return {std::stoi(set.at("ui.video_mode_width")), std::stoi(set.at("ui.video_mode_height"))};
}

// The game's start-up rule for its screen.
Size GameScreen(Size mode) {
  if (mode.width * mode.height <= 1280 * 720) return mode;
  return {std::min(mode.width, 1280), std::min(mode.height, 720)};
}

}  // namespace

int main(int argc, char** argv) {
  const Size asked[] = {{640, 480},   {800, 600},   {1024, 600},  {1024, 768},  {960, 720},  {1280, 720},
                        {1280, 800},  {1280, 960},  {1600, 1200}, {1920, 1080}, {3440, 1440}};
  Check(GameScreen({1024, 768}) == Size{1024, 768}, "left alone, the game keeps a small mode as its screen");

  std::map<std::string, std::string> set;
  larecomp::settings::PinGameScreen([&](const char* name, const char* value) { set[name] = value; });
  for (const Size size : asked) {
    Check(GameScreen(VideoMode(set, size)) == Size{1280, 720}, "the game's screen is 1280x720 at every window size");
  }

  // The app's startup code makes the call.
  const auto src = argc > 1 ? std::filesystem::path(argv[1])
                            : std::filesystem::path(__FILE__).parent_path().parent_path();
  std::ifstream input(src / "larecomp_app.cpp", std::ios::binary);
  const std::string app{std::istreambuf_iterator<char>(input), {}};
  Check(app.find("ls::PinGameScreen(def);") != std::string::npos, "LarecompApp pins the game's screen");
  // The video mode is no longer the window's size, so the ultrawide maths takes its first size from the window.
  Check(app.find("SetWindowSize(GetUI().GetVideoMode()") == std::string::npos,
        "the first window size does not come from the video mode");

  if (g_failed != 0) {
    std::printf("%d of %d checks FAILED\n", g_failed, g_checks);
    return 1;
  }
  std::printf("%d checks passed\n", g_checks);
  return 0;
}
