#include "mod_session.h"
#include "mc_engine/modloader/features/mod_data_scan.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>

using larecomp::mods::Route;

int main() {
  if (!larecomp::mods::IsOneShot(true, true) || larecomp::mods::IsOneShot(true, false) ||
      larecomp::mods::IsOneShot(false, true)) {
    std::fprintf(stderr, "only a command-line request should select the one-session switch\n");
    return EXIT_FAILURE;
  }
  for (const Route route : {Route::kArchive, Route::kTextures, Route::kTextureDump, Route::kModData,
                            Route::kMusic, Route::kMaterials, Route::kCityCache,
                            Route::kStrings, Route::kFonts, Route::kKeycaps, Route::kBrowser}) {
    if (!larecomp::mods::Enabled(route, false) || larecomp::mods::Enabled(route, true)) {
      std::fprintf(stderr, "mod route %d did not follow the one-session switch\n", int(route));
      return EXIT_FAILURE;
    }
  }
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() /
      ("larecomp-mod-session-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!fs::create_directory(root)) return EXIT_FAILURE;
  fs::create_directories(root / "one" / "rigs");
  std::ofstream(root / "one" / "warps.txt") << "test 0 0 0\n";
  std::ofstream(root / "one" / "rigs" / "car.toml") << "# test\n";
  const bool ordinary = mc::modloader::ScanModDataFiles(root, "warps.txt", false).size() == 1 &&
      mc::modloader::ScanModDataFolderFiles(root, "rigs", ".toml", false).size() == 1;
  const bool disabled = mc::modloader::ScanModDataFiles(root, "warps.txt", true).empty() &&
      mc::modloader::ScanModDataFolderFiles(root, "rigs", ".toml", true).empty();
  fs::remove(root / "one" / "rigs" / "car.toml");
  fs::remove(root / "one" / "warps.txt");
  fs::remove(root / "one" / "rigs");
  fs::remove(root / "one");
  fs::remove(root);
  if (!ordinary || !disabled) {
    std::fprintf(stderr, "mod data did not follow the one-session switch\n");
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
