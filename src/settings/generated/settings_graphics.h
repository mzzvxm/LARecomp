#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class GraphicsSettings final : public rex::SettingOwner {
 public:
  GraphicsSettings() : SettingOwner("larecomp") {}

  REX_SETTING(std::string, larecomp_texture_folder, "", "Folder the texture dumps are written to. Empty: textures_dump/ in the "
                      "mod folder (modloader/, mods/ or models/ beside the executable)", rex::kDebugOnly);

};

inline larecomp::StaticImmortal<GraphicsSettings> g_graphics_storage;
inline constexpr GraphicsSettings& g_graphics = g_graphics_storage.value;

constinit inline auto& larecomp_texture_folder = g_graphics.larecomp_texture_folder;

}  // namespace larecomp::settings
