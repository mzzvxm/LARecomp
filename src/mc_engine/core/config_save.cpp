#include "config_save.h"
#include "gpu/gfx_preset.h"
#include "os/utf8.h"
#include "settings/immortal.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

#include "mc_engine/online/server_alias.h"
#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include "profile/larecomp_profile_store.h"

namespace larecomp {

namespace {

namespace pf = larecomp::profiles;
namespace gp = mcla::gpu::gfx_preset;

bool IsLaunchOnlyModSwitch(std::string_view name) {
  return name == "play_without_mods" || name == "larecomp.play_without_mods";
}

bool IsDigits(std::string_view s) {
  return !s.empty() && std::all_of(s.begin(), s.end(),
                                   [](unsigned char c) { return std::isdigit(c) != 0; });
}

// A TOML integer or float, bare: [+-] digits without a leading zero, then an
// optional .digits and an optional e[+-]digits; or inf and nan.
bool IsTomlNumber(std::string_view v) {
  if (!v.empty() && (v[0] == '-' || v[0] == '+')) {
    v.remove_prefix(1);
  }
  if (v == "inf" || v == "nan") {
    return true;
  }
  std::string_view mantissa = v;
  const size_t e = v.find_first_of("eE");
  if (e != std::string_view::npos) {
    mantissa = v.substr(0, e);
    std::string_view exponent = v.substr(e + 1);
    if (!exponent.empty() && (exponent[0] == '-' || exponent[0] == '+')) {
      exponent.remove_prefix(1);
    }
    if (!IsDigits(exponent)) {
      return false;
    }
  }
  const size_t dot = mantissa.find('.');
  if (dot != std::string_view::npos) {
    if (!IsDigits(mantissa.substr(dot + 1))) {
      return false;
    }
    mantissa = mantissa.substr(0, dot);
  }
  return IsDigits(mantissa) && (mantissa == "0" || mantissa[0] != '0');
}

// TOML integers are 64-bit signed.
bool IsTomlInteger(std::string_view v) {
  int64_t parsed = 0;
  const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), parsed);
  return ec == std::errc() && end == v.data() + v.size() && IsTomlNumber(v);
}

}  // namespace

std::optional<std::string> CvarTomlValue(std::string_view name, std::string_view value) {
  // The online client is given the official server's numeric address; the file gets the server's name.
  std::string shown;
  if (name == "mcla_online_server") {
    shown = larecomp::server_alias::ShownAddress(std::string(value));
    value = shown;
  }
  const larecomp::cvar::FlagEntry* info = larecomp::cvar::GetFlagInfo(name);
  bool bare = false;
  if (info) {
    switch (info->type) {
      case larecomp::cvar::FlagType::String:
        break;
      case larecomp::cvar::FlagType::Boolean:
        bare = value == "true" || value == "false";
        if (!bare) {
          return std::nullopt;
        }
        break;
      case larecomp::cvar::FlagType::Double:
        bare = IsTomlNumber(value);
        if (!bare) {
          return std::nullopt;
        }
        break;
      case larecomp::cvar::FlagType::Command:
        return std::nullopt;
      case larecomp::cvar::FlagType::Int32:
      case larecomp::cvar::FlagType::Int64:
      case larecomp::cvar::FlagType::Uint32:
      case larecomp::cvar::FlagType::Uint64:
        bare = IsTomlInteger(value);
        if (!bare) {
          return std::nullopt;
        }
        break;
    }
  } else {
    // Not registered here, so its type is unknown. A pause-menu row can still
    // hold a value for it (graphics_backend on an SDK without that cvar): a bare
    // word such as `graphics_backend = vulkan` is not TOML and made the whole
    // file unreadable.
    bare = value == "true" || value == "false" || IsTomlNumber(value);
  }
  if (bare) {
    return std::string(value);
  }
  if (!os::IsValidUtf8(value)) {
    return std::nullopt;
  }
  return pf::QuoteTomlString(value);
}

namespace {

using Edits = std::vector<pf::ConfigEdit>;

// The value each cvar had right after LARecomp's startup code set it, as the
// cvar's own getter prints it, so it compares with a later read of the same getter.
std::mutex g_startup_mutex;
std::unordered_map<std::string, std::string>& StartupValues() {
  static std::unordered_map<std::string, std::string>& values = larecomp::Leak<std::unordered_map<std::string, std::string>>();
  return values;
}

// The cvars a save never writes (NoteSessionOnlyCvar).
std::unordered_set<std::string>& SessionOnly() {
  static std::unordered_set<std::string>& names = larecomp::Leak<std::unordered_set<std::string>>();
  return names;
}

bool IsSessionOnly(const std::string& name) {
  std::lock_guard<std::mutex> lock(g_startup_mutex);
  return SessionOnly().count(name) != 0;
}

bool AtStartupValue(const std::string& name, const std::string& value) {
  std::lock_guard<std::mutex> lock(g_startup_mutex);
  const auto it = StartupValues().find(name);
  return it != StartupValues().end() && it->second == value;
}

// The cvars a scene holds right now (SetCvarForScene): the value each had before the scene took it and where that value came from.
using SceneHold = CvarHold;
std::recursive_mutex g_scene_mutex;
std::unordered_map<std::string, SceneHold>& SceneHolds() {
  static std::unordered_map<std::string, SceneHold>& holds = larecomp::Leak<std::unordered_map<std::string, SceneHold>>();
  return holds;
}

// Adds the edit for `name`, or replaces the one already there.
void Put(Edits& edits, const std::string& name, std::optional<std::string> value,
         bool update_only) {
  if (!value) {
    REXLOG_WARN("Config: {} not saved, its value cannot be written as TOML", name);
    return;
  }
  for (pf::ConfigEdit& edit : edits) {
    if (edit.key == name) {
      edit.value = std::move(value);
      edit.update_only = update_only;
      return;
    }
  }
  edits.push_back({name, std::move(value), update_only});
}

// Keys that ApplyPlayerConfig or a setting's alias still reads from an older file under another name. The value they give
// wins over the registered default, so a player's return to the default needs a line of its own.
struct OldKey {
  std::string_view setting;
  std::string_view old_key;
};
constexpr OldKey kOldKeys[] = {
    {"gpu.resolution_scale_x", "resolution_scale"},
    {"gpu.resolution_scale_y", "resolution_scale"},
    {"hid.drivers", "input_backend"},
    {"mcla_gpu_side_mirrors", "mcla_gpu_car_mirror_rt"},
    {"mcla_gpu_side_mirrors", "larecomp.mcla_gpu_car_mirror_rt"},
    {"mcla_gpu_light_shadows", "mcla_gpu_headlight_shadows"},
};

bool Write(const std::filesystem::path& path, const Edits& edits) {
  if (path.empty()) {
    REXLOG_ERROR("Config: no path to save to");
    return false;
  }
  if (edits.empty()) {
    REXLOG_DEBUG("Config: nothing was changed, {} left alone", pf::Utf8FromPath(path));
    return true;
  }
  if (!pf::EditConfig(path, edits)) {
    REXLOG_ERROR("Config: could not write {}; the file is as it was", pf::Utf8FromPath(path));
    return false;
  }
  REXLOG_INFO("Saved config to {}", pf::Utf8FromPath(path));
  return true;
}

}  // namespace

// The cvars whose line a save writes whatever their value is (NoteKeptCvar).
std::unordered_set<std::string>& Kept() {
  static std::unordered_set<std::string>& names = larecomp::Leak<std::unordered_set<std::string>>();
  return names;
}

void NoteKeptCvar(std::string_view name) {
  std::lock_guard<std::mutex> lock(g_startup_mutex);
  Kept().insert(std::string(name));
}

bool IsKeptCvar(std::string_view name) {
  std::lock_guard<std::mutex> lock(g_startup_mutex);
  return Kept().count(std::string(name)) != 0;
}

void NoteSessionOnlyCvar(std::string_view name) {
  std::lock_guard<std::mutex> lock(g_startup_mutex);
  SessionOnly().insert(std::string(name));
}

void NoteStartupCvar(std::string_view name) {
  std::string value = larecomp::cvar::GetFlagByName(name);
  std::lock_guard<std::mutex> lock(g_startup_mutex);
  StartupValues()[std::string(name)] = std::move(value);
}

bool IsAtStartupValue(std::string_view name) {
  return AtStartupValue(std::string(name), larecomp::cvar::GetFlagByName(name));
}

namespace {

using HoldLayer = CvarHold::Layer;

bool SetHold(std::string_view name, std::string_view value, HoldLayer layer) {
  const rex::SettingsBatch batch;
  const std::lock_guard lock(g_scene_mutex);
  const auto* info = larecomp::cvar::GetFlagInfo(name);
  if (!info) return false;
  const std::string key(name);
  auto& holds = SceneHolds();
  auto it = holds.find(key);
  const bool first = it == holds.end();
  if (first) it = holds.emplace(key, SceneHold{info->getter(), info->source, {}, {}}).first;
  SceneHold& hold = it->second;
  // A lower-layer change must leave the scene's effective value alone.
  if (hold.Visible(layer) && !larecomp::cvar::SetFlagByName(name, value)) {
    if (first) holds.erase(it);
    return false;
  }
  hold.*layer = std::string(value);
  return true;
}

bool RestoreHold(std::string_view name, HoldLayer layer, bool keep) {
  const rex::SettingsBatch batch;
  const std::lock_guard lock(g_scene_mutex);
  auto& holds = SceneHolds();
  const auto it = holds.find(std::string(name));
  if (it == holds.end() || !(it->second.*layer)) return false;
  SceneHold& hold = it->second;
  hold.Remove(layer, keep ? std::optional{cvar::Source::kRuntime} : std::nullopt);
  if (hold.scene) return true;
  if (hold.preset) return larecomp::cvar::SetFlagByName(name, *hold.preset);
  const bool ok = larecomp::cvar::RestoreValue(name, hold.value, hold.source);
  holds.erase(it);
  return ok;
}

}  // namespace

bool SetCvarForScene(std::string_view name, std::string_view value) {
  return SetHold(name, value, &SceneHold::scene);
}

bool RestoreCvarForScene(std::string_view name) {
  return RestoreHold(name, &SceneHold::scene, false);
}

cvar::Source CvarSourceUnderHolds(std::string_view name) {
  const std::lock_guard lock(g_scene_mutex);
  const auto it = SceneHolds().find(std::string(name));
  return it == SceneHolds().end() ? cvar::GetFlagSource(name) : it->second.source;
}

bool SetCvarForPreset(std::string_view name, std::string_view value) {
  return SetHold(name, value, &SceneHold::preset);
}

bool RestoreCvarForPreset(std::string_view name, bool keep) {
  return RestoreHold(name, &SceneHold::preset, keep);
}

bool SaveCvarsToConfig(const std::filesystem::path& path, const HeldCvars& held, CvarSaveExclusion exclude) {
  Edits edits;
  // Only cvars whose last writer was SetFlagByName: a menu, the settings panel,
  // the console. A value that came from the command line, the environment or the
  // file itself is not a change, and the file keeps its line for the last one.
  // The same for a value LARecomp's startup code gave (NoteStartupCvar) and that
  // nobody has changed since: it is not the player's choice. A line the file has
  // already still follows the value, so a cvar the player changed, saved and then
  // put back is not left at the changed value.
  // Debug settings normally last one session and a tester's hand-written line keeps its value.
  // The preset origin uses the debug tag to keep it out of player controls, and is saved as
  // bookkeeping alongside CUSTOM. (`held`, below, is also unaffected by the debug tag.)
  // CHECK: save and reload an edit made through the pause menu in the full game.
  // A cvar a scene holds (the trailer toolkit's `set` key) is judged by what it was before the scene took it: the scene's value is not
  // the player's choice, so it is never written, and a value the player had changed earlier is written as the player left it.
  std::unique_lock hold_lock(g_scene_mutex);
  const auto& scene_holds = SceneHolds();
  const auto from_hold = scene_holds.find(std::string(gp::kFromSetting));
  const std::string from = from_hold == scene_holds.end() ? larecomp::cvar::GetFlagByName(gp::kFromSetting)
                                                        : from_hold->second.value;
  gp::Preset custom_base = gp::Preset::kCustom;
  gp::Parse(gp::MigrateId(from), &custom_base);
  // The held hour. While the day runs, time_of_day.cpp keeps time_of_day at the world's hour and marks that as a startup
  // value, so a save leaves it out. Once HOLD TIME is on, that hour is what the next start must have. A scene's own hold
  // is not the player's: the switch is judged by what it was before the scene took it.
  const auto switch_hold = scene_holds.find("time_of_day_hold");
  const bool hour_held = (switch_hold == scene_holds.end() ? larecomp::cvar::GetFlagByName("time_of_day_hold")
                                                           : switch_hold->second.value) == "true";
  for (const std::string& name : larecomp::cvar::ListFlags()) {
    if (exclude && exclude(name)) continue;
    if (IsLaunchOnlyModSwitch(name)) continue;
    // Detailed Logs temporarily overrides this SDK setting; keep the player's file value.
    if (name == "log_level" && larecomp::settings::detailed_logs.Get()) {
      continue;
    }
    const larecomp::cvar::FlagEntry* info = larecomp::cvar::GetFlagInfo(name);
    if (!info) {
      continue;
    }
    const auto hold = scene_holds.find(name);
    CvarSaveFacts facts;
    facts.is_command = info->type == larecomp::cvar::FlagType::Command;
    facts.session_only = IsSessionOnly(name);
    facts.changed_this_session = info->source == larecomp::cvar::Source::kRuntime;
    // EXTRAS stays open across F4 saves. Persist the final choice even
    // when the player turns extended bumpers back on before leaving.
    facts.debug_only = info->is_debug_only && name != gp::kFromSetting && name != "extra_vinyl_layers";
    facts.held_by_scene = hold != scene_holds.end();
    facts.changed_before_scene = facts.held_by_scene && hold->second.source == larecomp::cvar::Source::kRuntime;
    facts.kept = IsKeptCvar(name);
    const CvarSaveAction action = DecideCvarSave(facts);
    if (action == CvarSaveAction::kSkip) {
      continue;
    }
    if (action == CvarSaveAction::kPutDefault) {
      // Not the live value, whatever set it: only a line the file has is put back to the default.
      Put(edits, name, CvarTomlValue(name, info->default_value), true);
      continue;
    }
    const std::string value =
        action == CvarSaveAction::kWriteBeforeScene ? hold->second.value : info->getter();
    // Save an explicit OFF even if this is the first write of the new toggle. A legacy "rr"
    // line can still supply the startup value until the file contains the new key.
    // Save an explicit preset even when it equals the registered default. The first-start preset can differ.
    // CHECK: choose VANILLA on a machine that starts in ENHANCED and verify it survives a restart.
    // A covered row changed back to its registered default can still override CUSTOM's base.
    const std::string_view inherited = gp::CellOf(name, custom_base);
    const bool overrides_base = !inherited.empty() && value != inherited;
    const bool held_hour = hour_held && name == "time_of_day";
    const bool unchanged = name != "mcla_gpu_vendor_denoiser" && name != gp::kPresetSetting && !facts.kept && !overrides_base &&
                           !held_hour &&
                           (value == info->default_value || AtStartupValue(name, value));
    Put(edits, name, CvarTomlValue(name, value), unchanged);
  }
  hold_lock.unlock();
  for (pf::ConfigEdit& edit : edits) {
    for (const OldKey& old : kOldKeys) {
      if (edit.key == old.setting) edit.old_keys.emplace_back(old.old_key);
    }
  }
  for (const auto& [name, value] : held) {
    if (exclude && exclude(name)) continue;
    if (IsLaunchOnlyModSwitch(name)) continue;
    Put(edits, name, CvarTomlValue(name, value), false);
  }
  return Write(path, edits);
}

bool SaveHeldCvarsToConfig(const std::filesystem::path& path, const HeldCvars& held) {
  Edits edits;
  for (const auto& [name, value] : held) {
    if (IsLaunchOnlyModSwitch(name)) continue;
    Put(edits, name, CvarTomlValue(name, value), false);
  }
  return Write(path, edits);
}

}  // namespace larecomp
