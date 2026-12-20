#include "mc_engine/core/texture_dump.h"
#include "settings/larecomp_settings.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <rex/settings_registry.h>

int main() {
  namespace fs = std::filesystem;
  auto& registry = rex::GetSettingsRegistry();
  if (!larecomp::settings::RegisterAll(registry)) return 1;
  const auto root = fs::temp_directory_path() /
      ("larecomp-texture-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!fs::create_directory(root)) return 1;
  const std::array<uint8_t, 128> pixels{};
  auto dump = [&](uint64_t hash) {
    mcla::DumpGuestTexture(root, hash, 1, 1, 1, false, rex::xenos::TextureFormat::k_8_8_8_8,
                           rex::xenos::Endian::kNone, pixels.data(), pixels.size());
  };
  dump(1);
  size_t before = 0;
  for (const auto& file : fs::directory_iterator(root)) if (file.is_regular_file()) ++before;
  const bool set = registry.SetText(rex::SettingLayer::kCommandLine,
                                    "larecomp.play_without_mods", "true").has_value();
  dump(2);
  size_t after = 0;
  for (const auto& file : fs::directory_iterator(root)) {
    if (file.is_regular_file()) { ++after; fs::remove(file.path()); }
  }
  fs::remove(root);
  if (!set || before != 1 || after != 1) {
    std::fprintf(stderr, "texture dump must follow the one-session switch\n");
    return 1;
  }
  return 0;
}
