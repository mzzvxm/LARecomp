#include "mod_data.h"
#include "settings/larecomp_settings.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

#include <rex/platform/file.h>
#include <rex/settings_registry.h>

int main() {
  namespace fs = std::filesystem;
  auto& registry = rex::GetSettingsRegistry();
  if (!larecomp::settings::RegisterAll(registry)) return 1;
  const fs::path root = rex::platform::GetExecutableFolder() / "modloader";
  std::error_code ec;
  if (!fs::create_directory(root, ec)) {
    std::fprintf(stderr, "test needs an executable folder without a modloader folder\n");
    return 1;
  }
  const fs::path mod = root / "example";
  const fs::path rigs = mod / "rigs";
  fs::create_directories(rigs, ec);
  std::ofstream(mod / "warps.txt") << "fixture\n";
  std::ofstream(rigs / "car.toml") << "# fixture\n";
  const bool found_file = FindModDataFiles("warps.txt").size() == 1;
  const bool found_folder = FindModDataFolderFiles("rigs", ".toml").size() == 1;
  const bool set = registry.SetText(rex::SettingLayer::kCommandLine,
                                    "larecomp.play_without_mods", "true").has_value();
  const bool skipped_file = FindModDataFiles("warps.txt").empty();
  const bool skipped_folder = FindModDataFolderFiles("rigs", ".toml").empty();
  fs::remove(rigs / "car.toml", ec);
  fs::remove(mod / "warps.txt", ec);
  fs::remove(rigs, ec);
  fs::remove(mod, ec);
  fs::remove(root, ec);
  if (!found_file || !found_folder || !set || !skipped_file || !skipped_folder) {
    std::fprintf(stderr, "mod-data entry points must follow the one-session switch\n");
    return 1;
  }
  return 0;
}
