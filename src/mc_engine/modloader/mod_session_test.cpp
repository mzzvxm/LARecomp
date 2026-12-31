#include "mod_session.h"
#include "mc_engine/modloader/features/mod_data_scan.h"
#include "mc_engine/music/music_sources.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <vector>

using larecomp::mods::Route;

int main() {
  // A crash immediately after scanning must leave a positive count in the log,
  // before an archive is built or the guest mounts it.
  struct Scanned { std::string mod_name; };
  std::vector<size_t> startup;
  larecomp::mods::SessionCount early(false, [&](size_t n) { startup.push_back(n); }, true);
  const std::vector<Scanned> scanned{{"example"}, {"example"}};
  larecomp::mods::AcceptScannedMods(scanned, [&](const auto& name) {
    early.Accept(larecomp::mods::ModFolderOrigin(name));
  });
  if (startup != std::vector<size_t>{1}) {
    std::fprintf(stderr, "a scan must report its mod before archive construction\n");
    return EXIT_FAILURE;
  }
  early.FinishScan();
  early.Accept(larecomp::mods::ModFolderOrigin("example"));
  if (startup != std::vector<size_t>{1}) return EXIT_FAILURE;
  std::vector<size_t> empty;
  larecomp::mods::SessionCount no_mods(false, [&](size_t n) { empty.push_back(n); }, true);
  no_mods.FinishScan();
  if (empty != std::vector<size_t>{0}) return EXIT_FAILURE;
  std::vector<size_t> logged;
  larecomp::mods::SessionCount count(false, [&](size_t n) { logged.push_back(n); });
  if (logged != std::vector<size_t>{0}) {
    std::fprintf(stderr, "a session starts with zero accepted mods\n");
    return EXIT_FAILURE;
  }
  count.Accept("one");
  count.Accept("one");
  if (logged != std::vector<size_t>{0, 1}) {
    std::fprintf(stderr, "a mod is counted once even when more than one input loads\n");
    return EXIT_FAILURE;
  }
  count.Accept("two");
  if (logged != std::vector<size_t>{0, 1, 2}) {
    std::fprintf(stderr, "a later accepted mod updates the session count\n");
    return EXIT_FAILURE;
  }
  count.Retract("two");
  count.Retract("two");
  count.Retract("never accepted");
  if (logged != std::vector<size_t>{0, 1, 2, 1}) {
    std::fprintf(stderr, "a mod taken back is no longer counted\n");
    return EXIT_FAILURE;
  }
  std::vector<size_t> clean;
  std::vector<std::string> warnings;
  larecomp::mods::SessionCount disabled_count(true, [&](size_t n) { clean.push_back(n); }, false,
      [&](std::string_view source) { warnings.emplace_back(source); });
  disabled_count.Accept("one");
  disabled_count.Accept("one");
  disabled_count.Accept("two");
  if (clean != std::vector<size_t>{0} || warnings != std::vector<std::string>{"one", "two"}) {
    std::fprintf(stderr, "a clean session must warn once per loaded source and stay at zero\n");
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
  const std::string off = larecomp::mods::RoutePolicy(true);
  const std::string on = larecomp::mods::RoutePolicy(false);
  for (const char* route : {"archive", "textures", "texture-dump", "mod-data", "music", "materials",
                            "city-cache", "strings", "fonts", "keycaps", "browser"}) {
    if (off.find(std::string(route) + "=off") == std::string::npos ||
        on.find(std::string(route) + "=on") == std::string::npos) {
      std::fprintf(stderr, "route policy must report both values for %s\n", route);
      return EXIT_FAILURE;
    }
  }
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() /
      ("larecomp-mod-session-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!fs::create_directory(root)) return EXIT_FAILURE;
  fs::create_directories(root / "one" / "rigs");
  fs::create_directory(root / "music");
  const std::vector<fs::path> music_folders{root / "missing", root / "music"};
  if (mc::music::HasMusicFiles(music_folders)) return EXIT_FAILURE;
  std::ofstream(root / "music" / "original.MP3") << "fixture\n";
  std::vector<size_t> music_startup;
  larecomp::mods::SessionCount music_count(false, [&](size_t n) { music_startup.push_back(n); }, true);
  if (mc::music::HasMusicFiles(music_folders)) music_count.Accept("source:custom music");
  if (music_startup != std::vector<size_t>{1}) {
    std::fprintf(stderr, "music input must be found before music construction\n");
    return EXIT_FAILURE;
  }
  for (const char* file : {"warps.txt", "glows.bin", "lights.bin", "breakables.bin"})
    std::ofstream(root / "one" / file) << "fixture\n";
  std::ofstream(root / "one" / "rigs" / "car.toml") << "# test\n";
  std::vector<size_t> data_startup;
  larecomp::mods::SessionCount data_count(false, [&](size_t n) { data_startup.push_back(n); }, true);
  auto accept_data = [&](const auto& name) { data_count.Accept(larecomp::mods::ModFolderOrigin(name)); };
  mc::modloader::AcceptPresentModData(root, true, accept_data);
  if (!data_startup.empty()) return EXIT_FAILURE;
  mc::modloader::AcceptPresentModData(root, false, accept_data);
  if (data_startup != std::vector<size_t>{1}) {
    std::fprintf(stderr, "data-only mods must be counted before their consumers run\n");
    return EXIT_FAILURE;
  }
  bool scans_ok = true;
  for (const char* file : {"warps.txt", "glows.bin", "lights.bin", "breakables.bin"}) {
    if (mc::modloader::ScanModDataFiles(root, file, false).size() != 1 ||
        !mc::modloader::ScanModDataFiles(root, file, true).empty()) {
      std::fprintf(stderr, "%s scan did not follow the one-session switch\n", file);
      scans_ok = false;
    }
  }
  if (mc::modloader::ScanModDataFolderFiles(root, "rigs", ".toml", false).size() != 1 ||
      !mc::modloader::ScanModDataFolderFiles(root, "rigs", ".toml", true).empty()) {
    std::fprintf(stderr, "rig scan did not follow the one-session switch\n");
    scans_ok = false;
  }
  fs::remove(root / "one" / "rigs" / "car.toml");
  for (const char* file : {"warps.txt", "glows.bin", "lights.bin", "breakables.bin"})
    fs::remove(root / "one" / file);
  fs::remove(root / "one" / "rigs");
  fs::remove(root / "one");
  fs::remove(root / "music" / "original.MP3");
  fs::remove(root / "music");
  fs::remove(root);
  if (!scans_ok) return EXIT_FAILURE;
  return EXIT_SUCCESS;
}
