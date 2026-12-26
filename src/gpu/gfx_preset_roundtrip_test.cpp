// Run with no arguments. Each save and reload uses a fresh process so it sees
// the same setting layers as a real game restart.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#ifdef _WIN32
#include <process.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <toml++/toml.hpp>
#include <rex/logging/logger.h>
#include <rex/setting.h>
#include <rex/settings_registry.h>

#include "gfx_preset_apply.h"
#include "gpu_class.h"
#include "mc_engine/core/config_save.h"
#include "mc_engine/ui/settings_visibility.h"
#include "mc_engine/menus/keyboard_save_filter.h"
#include "rt_tier.h"
#include "settings/larecomp_settings.h"

// The preset runtime normally gets its startup recommendation from the device.
namespace mcla::gpu::gpu_class {
bool Known() { return false; }
GpuClass Current() { return GpuClass::kHigh; }
RtTier CurrentRtTier() { return RtTier::kNone; }
}  // namespace mcla::gpu::gpu_class

namespace {

namespace gp = mcla::gpu::gfx_preset;
namespace cv = larecomp::cvar;
namespace ls = larecomp::settings;

constexpr std::string_view kFiltering = "mcla_gpu_anisotropy";
constexpr std::string_view kDebugSetting = "mcla_gpu_ui_sharp_background";
int g_checks = 0;
int g_failed = 0;

void Check(bool ok, std::string_view label) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::fprintf(stderr, "FAILED: %.*s\n", static_cast<int>(label.size()), label.data());
  }
}

void Expect(std::string_view name, std::string_view expected) {
  const auto actual = cv::GetFlagByName(name);
  if (actual != expected) {
    std::fprintf(stderr, "  got '%s', expected '%.*s'\n", actual.c_str(), static_cast<int>(expected.size()), expected.data());
  }
  Check(actual == expected, name);
}

void Save(const std::filesystem::path& path, gp::Preset origin, std::string_view edit, bool hold_overrides) {
  Check(gp::Current() == origin, "startup selects the saved named preset");
  for (const auto& row : gp::kRows) {
    Expect(row.cvar, gp::CellOf(row.cvar, origin));
  }
  Check(gp::NoteRowWrite(kFiltering), "editing a covered row selects CUSTOM");
  Check(cv::SetFlagByName(kFiltering, edit), "apply the filtering edit");
  Check(cv::SetFlagByName(kDebugSetting, "false"), "change an unrelated debug setting");
  if (hold_overrides) {
    Check(gp::SetSessionPreset(origin), "temporarily apply the Director preset");
    Expect(kFiltering, gp::CellOf(kFiltering, origin));
    Check(larecomp::SetCvarForScene(gp::kFromSetting, gp::kFromNone), "temporarily hold the origin");
  }
  Check(larecomp::SaveCvarsToConfig(path), "save to TOML");
  if (hold_overrides) {
    Check(larecomp::RestoreCvarForScene(gp::kFromSetting), "restore the origin");
    Check(gp::SetSessionPreset(std::nullopt), "release the Director preset");
    Expect(kFiltering, edit);
  }

  const auto saved = toml::parse_file(path.string());
  Check(saved[gp::kPresetSetting].value_or("") == gp::Id(gp::Preset::kCustom), "CUSTOM was saved");
  Check(saved[gp::kFromSetting].value_or("") == gp::Id(origin), "preset origin was saved");
  Check(saved[kFiltering].value_or("") == edit, "explicit filtering override was saved");
  Check(!saved.contains("disable_motion_blur"), "an untouched row at its inherited and registered default stays implicit");
  Check(!saved.contains(kDebugSetting), "the unrelated debug setting stays session-only");
}

void Read(gp::Preset origin, std::string_view edit) {
  Check(gp::Current() == gp::Preset::kCustom, "startup selects CUSTOM");
  Expect(gp::kFromSetting, gp::IsNamed(origin) ? gp::Id(origin) : gp::kFromNone);
  Expect(kFiltering, edit);
  Check(cv::GetFlagSource(kFiltering) == cv::Source::kConfig, "explicit filtering overrides the base at the file layer");
  for (const auto& row : gp::kRows) {
    if (row.cvar == kFiltering) continue;
    const auto* info = cv::GetFlagInfo(row.cvar);
    Check(info != nullptr, row.cvar);
    if (info) Expect(row.cvar, gp::IsNamed(origin) ? gp::CellOf(row.cvar, origin) : std::string_view(info->default_value));
  }
}

std::string_view FilteringEdit(gp::Preset origin) {
  return origin == gp::Preset::kEnhanced || origin == gp::Preset::kEnhancedRt ? "game" : "4";
}

int RunPhase(const char* self, const char* phase, const char* origin, const std::filesystem::path& path) {
  const std::string file = path.string();
#ifdef _WIN32
  const std::string quoted = '"' + file + '"';
  return static_cast<int>(_spawnlp(_P_WAIT, self, self, phase, origin, quoted.c_str(), nullptr));
#else
  const pid_t pid = fork();
  if (pid == 0) {
    execl(self, self, phase, origin, file.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) < 0) return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

bool WriteFixture(const std::filesystem::path& path, const std::string& text) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file << text;
  file.close();
  Check(static_cast<bool>(file), "write a disposable config fixture");
  return static_cast<bool>(file);
}

// Stand-ins for the SDK's graphics and input settings, which this program does not link.
class GraphicsStandIn final : public rex::SettingOwner {
 public:
  GraphicsStandIn() : SettingOwner("gpu") {}
  REX_SETTING(i32, resolution_scale_x, 1, "Draw resolution scale X");
  REX_SETTING(i32, resolution_scale_y, 1, "Draw resolution scale Y");
};
class InputStandIn final : public rex::SettingOwner {
 public:
  InputStandIn() : SettingOwner("hid") {}
  REX_SETTING(std::string, drivers, "sdl3", "Input drivers");
};

// A file with an older spelling of a setting: the player picks the default in the game ("set"), and the next start ("check")
// must still have the default.
struct OldKeyCase {
  const char* name;
  const char* file;
  const char* setting;
  const char* choice;
  const char* after = nullptr;  // what the next start has, where the save cannot add the line
};
constexpr OldKeyCase kOldKeyCases[] = {
    {"scale", "resolution_scale = 2\n", "resolution_scale", "1"},
    {"input", "input_backend = \"xinput\"\n", "hid.drivers", "sdl3"},
    {"mirrors", "mcla_gpu_car_mirror_rt = \"off\"\n", "mcla_gpu_side_mirrors", "on"},
    {"light-shadows", "mcla_gpu_headlight_shadows = \"off\"\n", "mcla_gpu_light_shadows", "auto"},
    {"scoped-mirrors", "larecomp.mcla_gpu_car_mirror_rt = \"off\"\n", "mcla_gpu_side_mirrors", "on"},
    {"mirrors-table", "[larecomp]\nmcla_gpu_car_mirror_rt = \"off\"\n", "mcla_gpu_side_mirrors", "on"},
    // Hand-typed tables: the choice goes into the table, and the file still loads with its other settings.
    {"scale-table", "resolution_scale = 2\n[gpu]\nvsync = false\n", "resolution_scale", "1"},
    {"scale-table-pick", "resolution_scale = 2\n[gpu]\nvsync = false\n", "resolution_scale", "3"},
    {"input-table", "input_backend = \"xinput\"\r\n[hid]\r\nvibration = false\r\n", "hid.drivers", "sdl3"},
    {"table-holds-key", "[gpu]\nresolution_scale_x = 2\nresolution_scale_y = 2\nvsync = false\n", "resolution_scale", "3"},
    {"table-at-end", "resolution_scale = 2\nvsync = false\n[gpu]", "resolution_scale", "1"},
    {"subtable", "resolution_scale = 2\n[gpu.xenos]\nstore_shaders = false\n", "resolution_scale", "1"},
    {"inline-table", "input_backend = \"xinput\"\nhid = { vibration = false }\n", "hid.drivers", "sdl3", "xinput"},
};

// Every setting an old-key file holds besides the one the case changes is still in the saved file.
void CheckKeptKeys(const toml::table& before, const toml::table& after) {
  for (auto&& [key, node] : before) {
    const std::string_view name = key.str();
    if (name.starts_with("resolution_scale") || name == "drivers") continue;
    const toml::node* kept = after.get(name);
    Check(kept != nullptr, "another setting is still there");
    if (kept && node.is_table() && kept->is_table()) CheckKeptKeys(*node.as_table(), *kept->as_table());
  }
}

void OldKey(std::string_view phase, const OldKeyCase& c, const std::filesystem::path& path) {
  auto& registry = rex::GetSettingsRegistry();
  GraphicsStandIn graphics;
  InputStandIn input;
  Check(static_cast<bool>(registry.Register(graphics)) && static_cast<bool>(registry.Register(input)), "register the stand-ins");
  Check(static_cast<bool>(ls::RegisterAll(registry)), "register player settings");
  (void)ls::ApplyPlayerConfig(registry, path);
  Check(static_cast<bool>(registry.Load(path, rex::SettingLayer::kFile)), "load the older file");
  if (phase == "old-set") {
    Check(ls::Get(c.setting) != c.choice, "the older key decides the value");
    Check(ls::Set(c.setting, c.choice), "pick the value");
    Check(larecomp::SaveCvarsToConfig(path), "save the choice");
    try {
      CheckKeptKeys(toml::parse(c.file), toml::parse_file(path.string()));
    } catch (const toml::parse_error& error) {
      std::fprintf(stderr, "  %s: %s\n", c.name, std::string(error.description()).c_str());
      Check(false, "the saved file loads");
    }
  } else {
    const char* expected = c.after ? c.after : c.choice;
    if (ls::Get(c.setting) != expected) std::fprintf(stderr, "  %s: got '%s'\n", c.name, ls::Get(c.setting).c_str());
    Check(ls::Get(c.setting) == expected, "the player's choice is still there after a restart");
  }
  ls::UnregisterAll();
  registry.Unregister(input);
  registry.Unregister(graphics);
}

void SaveLogLevel(const std::filesystem::path& path, std::string_view phase) {
  auto& registry = rex::GetSettingsRegistry();
  (void)rex::GetLogger();
  Check(static_cast<bool>(ls::RegisterAll(registry)), "register player settings");
  (void)ls::ApplyPlayerConfig(registry, path);
  Check(static_cast<bool>(registry.Load(path, rex::SettingLayer::kFile)), "load log fixture");
  if (phase == "log-on-present" || phase == "log-on-absent") {
    Check(cv::SetFlagByName("detailed_logs", "true"), "enable detailed logs");
    Check(static_cast<bool>(rex::GetLogger().level.Set(rex::SettingLayer::kRuntime, "debug")),
          "apply the temporary debug level");
  } else if (phase == "log-off-write") {
    Check(static_cast<bool>(rex::GetLogger().level.Set(rex::SettingLayer::kRuntime, "error")),
          "change the log level while detail is off");
  }
  Check(larecomp::SaveCvarsToConfig(path), "save log fixture");
  const auto saved = toml::parse_file(path.string());
  if (phase == "log-on-absent") {
    Check(!saved.contains("log_level"), "temporary debug does not add a log level");
  } else {
    const char* expected = phase == "log-on-present" ? "warn" : phase == "log-off-write" ? "error" : "debug";
    Check(saved["log_level"].value_or(std::string_view{}) == expected, "saved log level preserves the player's choice");
  }
  if (phase == "log-on-present" || phase == "log-on-absent") {
    Check(saved["detailed_logs"].value_or(false), "detailed logs remains saved");
  }
  ls::UnregisterAll();
}

void SaveWithoutKeyboard(const std::filesystem::path& path) {
  auto& registry = rex::GetSettingsRegistry();
  Check(static_cast<bool>(ls::RegisterAll(registry)), "register player settings");
  (void)ls::ApplyPlayerConfig(registry, path);
  Check(static_cast<bool>(registry.Load(path, rex::SettingLayer::kFile)), "load keyboard fixture");
  Check(cv::SetFlagByName("kb_drive_gas", "J"), "change a keyboard key");
  Check(cv::SetFlagByName("kb_drive_brake", "Q"), "change another keyboard key");
  Check(cv::SetFlagByName("detailed_logs", "true"), "change an unrelated setting");
  const larecomp::HeldCvars held{{"kb_drive_brake", "P"}, {"kb_drive_camera_1_view", "2"}};
  Check(larecomp::SaveCvarsToConfig(path, held, &larecomp::keyboard_menu::IsKeyboardSetting),
        "save while excluding keyboard values");
  const auto saved = toml::parse_file(path.string());
  Check(saved["kb_drive_gas"].value_or(std::string_view{}) == "W,Up", "keep the original keyboard line");
  Check(saved["kb_drive_brake"].value_or(std::string_view{}) == "S,Down", "exclude a held keyboard value");
  Check(saved["kb_drive_camera_1_view"].value_or(-1) == 9, "exclude a held camera view");
  Check(saved["detailed_logs"].value_or(false), "save the unrelated setting");
  ls::UnregisterAll();
}

// HOLD TIME switched on over a running day. time_of_day.cpp keeps the setting at the world's hour and marks that write as a
// startup value, which a save leaves out; while the hour is held it is what the next start must have.
struct HourCase {
  const char* name;
  const char* file;
  const char* saved;  // the file's time_of_day after the save; nullptr: no line
  const char* next;   // the hour of the next start
};
constexpr HourCase kHourCases[] = {
    {"held", "", "17.4", "17.4"},
    {"held-over-a-line", "time_of_day = 9.0\n", "17.4", "17.4"},
    {"held-at-the-default", "", "12", "12"},
    {"not-held", "", nullptr, "12"},
    // A scene holds the switch and the player never did.
    {"scene-holds", "", nullptr, "12"},
    // A scene has another hour while the player's own is held.
    {"held-under-a-scene", "", "17.4", "17.4"},
    // Held by the file, and nothing gave the hour this run.
    {"held-by-the-file", "time_of_day_hold = true\n", nullptr, "12"},
};

void Hour(std::string_view phase, const HourCase& c, const std::filesystem::path& path) {
  auto& registry = rex::GetSettingsRegistry();
  Check(static_cast<bool>(ls::RegisterAll(registry)), "register player settings");
  (void)ls::ApplyPlayerConfig(registry, path);
  Check(static_cast<bool>(registry.Load(path, rex::SettingLayer::kFile)), "load hour fixture");
  const std::string_view name = c.name;
  if (phase == "hour-save") {
    if (name != "held-by-the-file") {
      Check(cv::SetFlagByName("time_of_day", name == "held-at-the-default" ? "12.0000" : "17.4000"), "the world's hour");
      larecomp::NoteStartupCvar("time_of_day");
      if (name == "scene-holds") {
        Check(larecomp::SetCvarForScene("time_of_day_hold", "true"), "a scene holds the hour");
      } else if (name != "not-held") {
        Check(cv::SetFlagByName("time_of_day_hold", "true"), "switch HOLD TIME on");
      }
      if (name == "held-under-a-scene") Check(larecomp::SetCvarForScene("time_of_day", "3"), "a scene's hour");
    }
    Check(cv::SetFlagByName("detailed_logs", "true"), "change an unrelated setting");
    Check(larecomp::SaveCvarsToConfig(path), "save hour fixture");
    const auto saved = toml::parse_file(path.string());
    const auto hour = saved["time_of_day"].value<double>();
    if (!c.saved) {
      Check(!hour, "no hour line is added");
    } else {
      if (!hour) std::fprintf(stderr, "  %s: no hour in the file\n", c.name);
      Check(hour && std::abs(*hour - std::stod(c.saved)) < 0.001, "the file has the held hour");
    }
  } else {
    Check(std::abs(ls::time_of_day.Get() - std::stod(c.next)) < 0.001, "the next start has the hour");
  }
  ls::UnregisterAll();
}

int RunFixtures(const char* self) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto dir = std::filesystem::temp_directory_path() / ("larecomp_preset_roundtrip_" + std::to_string(stamp));
  if (!std::filesystem::create_directory(dir)) return 2;
  const auto path = dir / "larecomp.toml";
  for (int i = 0; i < gp::kNamedCount; ++i) {
    const char* origin = gp::kIds[i];
    const std::string saved_origin = std::string(" = \"") + origin + "\"\n";
    if (WriteFixture(path, "mcla_gpu_preset" + saved_origin)) {
      Check(RunPhase(self, "save", origin, path) == 0, "save a named preset as CUSTOM");
      Check(RunPhase(self, "read", origin, path) == 0, "reload the game-written CUSTOM");
    }
    const std::string edit(FilteringEdit(static_cast<gp::Preset>(i)));
    if (WriteFixture(path, "mcla_gpu_preset = \"custom\"\nmcla_gpu_preset_from" + saved_origin +
                               "mcla_gpu_anisotropy = \"" + edit + "\"\n")) {
      Check(RunPhase(self, "read", origin, path) == 0, "load a launcher-written CUSTOM");
    }
  }
  if (WriteFixture(path, "mcla_gpu_preset = \"enhanced\"\n")) {
    Check(RunPhase(self, "save-held", "enhanced", path) == 0, "save while the Director holds overrides");
    Check(RunPhase(self, "read", "enhanced", path) == 0, "reload the player values from before the overrides");
  }
  for (const char* prefix : {"", "mcla_gpu_preset = \"custom\"\n"}) {
    if (WriteFixture(path, std::string(prefix) + "mcla_gpu_anisotropy = \"4\"\n")) {
      Check(RunPhase(self, "read", "none", path) == 0, "load a config without the origin key");
    }
  }
  for (const auto& [phase, initial] : {
           std::pair{"log-on-present", "log_level = \"warn\"\n"},
           std::pair{"log-on-absent", ""},
           std::pair{"log-off-write", "log_level = \"warn\"\n"},
           std::pair{"log-off-file-debug", "log_level = \"debug\"\n"},
       }) {
    if (WriteFixture(path, initial)) {
      Check(RunPhase(self, phase, "none", path) == 0, "save the logging level fixture");
    }
  }
  if (WriteFixture(path, "kb_drive_gas = \"W,Up\"\nkb_drive_brake = \"S,Down\"\nkb_drive_camera_1_view = 9\n"))
    Check(RunPhase(self, "keyboard-exclusion", "none", path) == 0, "save other settings without keyboard edits");
  for (const OldKeyCase& c : kOldKeyCases) {
    if (WriteFixture(path, c.file)) {
      Check(RunPhase(self, "old-set", c.name, path) == 0, "pick a default over an older key");
      Check(RunPhase(self, "old-check", c.name, path) == 0, "keep it after a restart");
    }
  }
  for (const HourCase& c : kHourCases) {
    if (WriteFixture(path, c.file)) {
      Check(RunPhase(self, "hour-save", c.name, path) == 0, c.name);
      Check(RunPhase(self, "hour-read", c.name, path) == 0, c.name);
    }
  }
  for (const char* fixture : {"flat", "scoped", "absent"}) {
    Check(RunPhase(self, "mod-save", fixture, path) == 0, "the clean-launch switch is not written by either game save");
  }
  if (WriteFixture(path, "extra_vinyl_layers = true\n")) {
    Check(RunPhase(self, "vinyl", "keep", path) == 0, "save other settings with extended bumpers");
    Check(RunPhase(self, "vinyl", "restore", path) == 0, "save off, then save on before closing Extras");
    Check(RunPhase(self, "vinyl", "keep", path) == 0, "restart after restoring extended bumpers");
    Check(RunPhase(self, "vinyl", "disable", path) == 0, "reload and disable extended bumpers");
    Check(RunPhase(self, "vinyl", "off", path) == 0, "restart after opting out");
  }
  if (WriteFixture(path, ""))
    Check(RunPhase(self, "vinyl", "off", path) == 0, "new players use stock bumpers");
  std::filesystem::remove(path);
  std::filesystem::remove(dir);
  std::printf("preset round trip fixtures: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 1) return RunFixtures(argv[0]);
  if (argc == 4 && std::string_view(argv[1]) == "keyboard-exclusion") {
    SaveWithoutKeyboard(argv[3]);
    return g_failed == 0 ? 0 : 1;
  }
  if (argc == 4 && std::string_view(argv[1]).starts_with("old-")) {
    for (const OldKeyCase& c : kOldKeyCases) {
      if (std::string_view(argv[2]) != c.name) continue;
      OldKey(argv[1], c, argv[3]);
      return g_failed == 0 ? 0 : 1;
    }
    return 2;
  }
  if (argc == 4 && std::string_view(argv[1]).starts_with("hour-")) {
    for (const HourCase& c : kHourCases) {
      if (std::string_view(argv[2]) != c.name) continue;
      Hour(argv[1], c, argv[3]);
      return g_failed == 0 ? 0 : 1;
    }
    return 2;
  }
  if (argc == 4 && std::string_view(argv[1]) == "vinyl") {
    auto& registry = rex::GetSettingsRegistry();
    if (!ls::RegisterAll(registry)) return 2;
    const std::filesystem::path path = argv[3];
    const std::string_view action = argv[2];
    (void)ls::ApplyPlayerConfig(registry, path);
    Check(static_cast<bool>(registry.Load(path, rex::SettingLayer::kFile)), "load bumper fixture");
    const auto* info = cv::GetFlagInfo("extra_vinyl_layers");
    Check(info && info->is_debug_only, "extended bumpers hidden from the SDK overlay");
    Check(ls::extra_vinyl_layers.Get() == (action != "off"), "startup bumper layout");
    Check(mcla::ui::VinylLayerRowCount() == (action != "off" ? 1 : 0), "Extras only offers an opt-out");
    const auto accept = [](const cv::FlagEntry&) { return true; };
    Check(info && !mcla::ui::ShouldShow(*info, accept), "F4 cannot enable extended bumpers");
    const auto* ordinary = cv::GetFlagInfo(kFiltering);
    Check(ordinary && mcla::ui::ShouldShow(*ordinary, accept), "ordinary F4 setting is visible");
    if (action == "disable" || action == "restore")
      Check(cv::SetFlagByName("extra_vinyl_layers", "false"), "turn off extended bumpers");
    Check(cv::SetFlagByName(kFiltering, "4"), "edit an unrelated setting");
    Check(larecomp::SaveCvarsToConfig(path), "save bumper fixture");
    const auto saved = toml::parse_file(path.string());
    Check(saved["extra_vinyl_layers"].value_or(false) == (action == "keep"), "saved bumper layout");
    if (action == "restore") {
      mcla::ui::FormRebuilds forms;
      for (int i = 0; i < 4; ++i) Check(forms.Take(false), "Display can rebuild four times");
      Check(!forms.Take(false), "Display limit reached");
      Check(forms.Take(true) && mcla::ui::VinylLayerRowCount() == 0, "Extras can still hide the disabled row");
      Check(!forms.Take(true), "only one extra guest form is reserved");
      Check(cv::SetFlagByName("extra_vinyl_layers", "true"), "restore extended bumpers in the open form");
      Check(larecomp::SaveCvarsToConfig(path), "save the restored bumper layout");
      Check(toml::parse_file(path.string())["extra_vinyl_layers"].value_or(false), "restored layout saved");
    }
    ls::UnregisterAll();
    return g_failed == 0 ? 0 : 1;
  }
  if (argc == 4 && std::string_view(argv[1]) == "mod-save") {
    auto& registry = rex::GetSettingsRegistry();
    if (!ls::RegisterAll(registry)) return 2;
    const std::filesystem::path path = argv[3];
    const std::string_view fixture = argv[2];
    const std::string initial = fixture == "flat" ? "play_without_mods = false\n" :
                                fixture == "scoped" ? "[larecomp]\nplay_without_mods = false\n" : "";
    const larecomp::HeldCvars held{{"play_without_mods", "true"}, {"larecomp.play_without_mods", "true"}};
    for (bool held_only : {false, true}) {
      Check(WriteFixture(path, initial), "write the clean-launch config fixture");
      Check(held_only ? larecomp::SaveHeldCvarsToConfig(path, held) : larecomp::SaveCvarsToConfig(path, held),
            "save the clean-launch config fixture");
      const auto saved = toml::parse_file(path.string());
      const bool unchanged = fixture == "flat" ? saved["play_without_mods"].value_or(true) == false :
                             fixture == "scoped" ? saved["larecomp"]["play_without_mods"].value_or(true) == false :
                             !saved.contains("play_without_mods") && !saved["larecomp"].is_table();
      Check(unchanged,
            "the game save preserves the pre-existing key or leaves it absent");
    }
    ls::UnregisterAll();
    return g_failed == 0 ? 0 : 1;
  }
  if (argc == 4 && std::string_view(argv[1]).starts_with("log-")) {
    SaveLogLevel(argv[3], argv[1]);
    return g_failed == 0 ? 0 : 1;
  }
  const std::string_view phase = argc == 4 ? argv[1] : "";
  const std::string_view from = argc == 4 ? argv[2] : "";
  gp::Preset origin = gp::Preset::kCustom;
  const bool named = gp::Parse(from, &origin) && gp::IsNamed(origin);
  const bool save = phase == "save" || phase == "save-held";
  if ((!save && phase != "read") || (!named && (save || from != gp::kFromNone))) {
    std::fprintf(stderr, "usage: preset_roundtrip_test [<save|save-held|read> <preset|none> <config>]\n");
    return 2;
  }

  auto& registry = rex::GetSettingsRegistry();
  if (!ls::RegisterAll(registry)) return 2;
  const auto* origin_info = cv::GetFlagInfo(gp::kFromSetting);
  Check(origin_info && origin_info->is_debug_only, "the origin stays hidden in settings metadata");
  const std::filesystem::path path = argv[3];
  const auto facts = ls::ApplyPlayerConfig(registry, path);
  Check(static_cast<bool>(registry.Load(path, rex::SettingLayer::kFile)), "SDK file load accepts the config");
  ls::MigrateGraphicsPresetIds();
  gp::Start(facts, path);
  const std::string_view edit = FilteringEdit(origin);
  if (save) Save(path, origin, edit, phase == "save-held");
  else Read(origin, edit);
  ls::UnregisterAll();

  std::printf("preset round trip %s %s: %d checks, %d failed\n", argv[1], argv[2], g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
