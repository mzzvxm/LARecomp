#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

#include <rex/setting.h>
#include <rex/settings_registry.h>
#include "settings/generated/settings_mods.h"
#include "mc_engine/modloader/mod_session_setting.h"

namespace {
namespace fs = std::filesystem;

class PathSettings final : public rex::SettingOwner {
 public:
  PathSettings() : SettingOwner("app") {}
  REX_SETTING(std::string, user_root, "default-root", "User data root");
};

constexpr struct {
  const char* flat;
  const char* scoped;
} kAliases[] = {
#include "settings/sdk_names.inc"
};

bool Check(bool ok, const char* label) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", label);
  return ok;
}

class ScratchFolder {
 public:
  explicit ScratchFolder(std::error_code& error) {
    const auto root = fs::temp_directory_path(error);
    if (error) return;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto prefix = "larecomp_sdk_config_test_" + std::to_string(stamp) + "_";
    for (unsigned suffix = 0; suffix < 32; ++suffix) {
      auto candidate = root / (prefix + std::to_string(suffix));
      if (fs::create_directory(candidate, error)) {
        path_.swap(candidate);
        return;
      }
      if (error && error != std::errc::file_exists) return;
    }
    error = std::make_error_code(std::errc::file_exists);
  }

  ~ScratchFolder() { Clean(); }
  ScratchFolder(const ScratchFolder&) = delete;
  ScratchFolder& operator=(const ScratchFolder&) = delete;

  const fs::path& path() const { return path_; }
  bool Clean() {
    if (path_.empty()) return true;
    std::error_code error;
    fs::remove_all(path_, error);
    if (!error) path_.clear();
    return !error;
  }

 private:
  fs::path path_;
};

bool Write(const fs::path& file, std::string_view text) {
  std::ofstream out(file, std::ios::binary);
  out << text;
  out.close();
  return out.good();
}

std::string Read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}
}  // namespace

int main() {
  std::error_code error;
  ScratchFolder scratch(error);
  if (error) {
    std::fprintf(stderr, "Could not create SDK config test directory: %s\n", error.message().c_str());
    return 1;
  }
  auto& registry = rex::GetSettingsRegistry();
  PathSettings paths;
  if (!Check(registry.Register(paths).has_value(), "register settings")) return 1;
  for (const auto& alias : kAliases) registry.AddAlias(alias.flat, alias.scoped);

  const auto config = scratch.path() / "larecomp.toml";
  constexpr std::string_view broken = "user_data_root = \"flat-root\"\n[broken\n";
  if (!Check(Write(config, broken), "write malformed fixture")) return 1;
  bool passed = Check(!registry.Load(config, rex::SettingLayer::kFile) && paths.user_root.Get() == "default-root",
                      "a malformed file leaves the default in effect");
  const auto failed_save = registry.Save(config);
  passed &= Check(!failed_save && !failed_save.error().GetDescription().empty(),
                  "saving malformed TOML reports an error");
  passed &= Check(Read(config) == broken, "failed Save preserves the original bytes");

  constexpr std::array<std::string_view, 2> mixed{
      "user_data_root = \"flat-root\"\napp = { user_root = \"scoped-root\" }\n",
      "app = { user_root = \"scoped-root\" }\nuser_data_root = \"flat-root\"\n",
  };
  for (const auto text : mixed) {
    if (!Check(Write(config, text), "write legacy and scoped keys")) return 1;
    passed &= Check(registry.Reset("app.user_root").has_value() &&
                        registry.Load(config, rex::SettingLayer::kFile).has_value() &&
                        paths.user_root.Get() == "flat-root",
                    "the flat alias wins regardless of text order");
    passed &= Check(paths.user_root.SetText(rex::SettingLayer::kRuntime, "updated-root").has_value() &&
                        registry.Save(config).has_value(),
                    "Save writes the changed scoped setting");
    const auto saved = Read(config);
    passed &= Check(saved.contains("flat-root") && saved.contains("updated-root") &&
                        registry.Reset("app.user_root").has_value() &&
                        registry.Load(config, rex::SettingLayer::kFile).has_value() &&
                        paths.user_root.Get() == "flat-root",
                    "Save preserves the legacy key and it still wins on reload");
  }
  registry.Unregister(paths);
  larecomp::settings::ModsSettings mods;
  passed &= Check(registry.Register(mods).has_value(), "register the game's mod settings");
  passed &= Check(Write(config, "[app]\nuser_root = \"kept\"\n") &&
                      registry.SetText(rex::SettingLayer::kCommandLine,
                                       "larecomp.play_without_mods", "true").has_value() &&
                      larecomp::mods::LockWithoutMods(registry, mods.play_without_mods).has_value() &&
                      mods.play_without_mods.Get() && registry.Save(config).has_value(),
                  "apply the one-session switch and save another setting");
  passed &= Check(!Read(config).contains("play_without_mods") && Read(config).contains("kept"),
                  "the one-session switch is not saved");
  passed &= Check(Write(config, "[larecomp]\nplay_without_mods = false\n") &&
                      registry.Save(config).has_value() &&
                      Read(config).contains("play_without_mods = false"),
                  "a pre-existing switch key keeps its value when the SDK saves");
  registry.Unregister(mods);
  larecomp::settings::ModsSettings file_mods;
  passed &= Check(registry.Register(file_mods).has_value() &&
                      Write(config, "[larecomp]\nplay_without_mods = true\n") &&
                      registry.Load(config, rex::SettingLayer::kFile).has_value() &&
                      larecomp::mods::LockWithoutMods(registry, file_mods.play_without_mods).has_value() &&
                      !larecomp::mods::WithoutMods(file_mods.play_without_mods) &&
                      registry.Save(config).has_value() &&
                      Read(config).contains("play_without_mods = true"),
                  "a hand-written key is kept but cannot start a no-mod session");
  registry.Unregister(file_mods);
  passed &= Check(scratch.Clean(), "remove SDK config test directory");
  return passed ? 0 : 1;
}
