#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class CarbonSettings final : public rex::SettingOwner {
 public:
  CarbonSettings() : SettingOwner("larecomp") {}

  // Menu instrumentation. Off by default because it is chatty, but it is what
  // mapped the garage UI in the first place: the state tree, the field dump that
  // found state+12, the activate/command stream. Keep it — turning it on again
  // beats rediscovering any of it.
  REX_SETTING(bool, carbon_menu_diag, false, "Log the garage menu state tree, per-state field dumps and the "
    "activate/command stream while the paint screen is open.", rex::kDebugOnly);

};

inline larecomp::StaticImmortal<CarbonSettings> g_carbon_storage;
inline constexpr CarbonSettings& g_carbon = g_carbon_storage.value;

constinit inline auto& carbon_menu_diag = g_carbon.carbon_menu_diag;

}  // namespace larecomp::settings
