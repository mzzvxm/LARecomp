#include "gpu/texture_mods.h"
#include "settings/larecomp_settings.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

#include <rex/platform/file.h>
#include <rex/settings_registry.h>

int main() {
  namespace fs = std::filesystem;
  auto& settings = rex::GetSettingsRegistry();
  if (!larecomp::settings::RegisterAll(settings)) return 1;
  const fs::path root = rex::platform::GetExecutableFolder() / "modloader";
  std::error_code ec;
  if (!fs::create_directory(root, ec)) {
    std::fprintf(stderr, "test needs an executable folder without a modloader folder\n");
    return 1;
  }
  const fs::path folder = root / "sample" / "textures_replace";
  fs::create_directories(folder, ec);
  const fs::path texture = folder / "0123456789abcdef.dds";
  std::ofstream(texture) << "fixture";
  mcla::gpu::TextureMods mods;
  mods.Initialize();
  const bool found = mods.Find(0x0123456789abcdefull) != nullptr;
  const bool set = settings.SetText(rex::SettingLayer::kCommandLine,
                                    "larecomp.play_without_mods", "true").has_value();
  mods.Initialize();
  const bool skipped = mods.empty();
  fs::remove(texture, ec);
  fs::remove(folder, ec);
  fs::remove(folder.parent_path(), ec);
  fs::remove(root, ec);
  if (!found || !set || !skipped) {
    std::fprintf(stderr, "texture replacement indexing must follow the one-session switch\n");
    return 1;
  }
  return 0;
}
