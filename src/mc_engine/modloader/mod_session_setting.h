#pragma once

#include "mod_session.h"
#include "settings/larecomp_settings.h"

namespace larecomp::mods {

// Lock the chosen command-line value before the SDK loads settings again.
// A locked layer is not saved, and leaves a hand-written config key alone.
inline bool WithoutMods(const rex::Setting<bool>& setting) {
  const auto entry = setting.GetEntry();
  return entry.text == "true" &&
         (entry.layer == rex::SettingLayer::kCommandLine || entry.layer == rex::SettingLayer::kLock);
}

inline rex::Result<void> LockWithoutMods(rex::SettingsRegistry& registry, const rex::Setting<bool>& setting) {
  return registry.SetText(rex::SettingLayer::kLock, setting.GetName(), WithoutMods(setting) ? "true" : "false");
}

inline bool WithoutMods() {
  return WithoutMods(settings::play_without_mods);
}

}  // namespace larecomp::mods
