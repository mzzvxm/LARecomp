#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class SettingsSettings final : public rex::SettingOwner {
 public:
  SettingsSettings() : SettingOwner("larecomp") {}

  REX_SETTING(bool, show_test_movie, false, "Show the TestMovie debug button in the pause menu", rex::kDebugOnly);

};

inline larecomp::StaticImmortal<SettingsSettings> g_settings_storage;
inline constexpr SettingsSettings& g_settings = g_settings_storage.value;

constinit inline auto& show_test_movie = g_settings.show_test_movie;

}  // namespace larecomp::settings
