#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class VideoSettings final : public rex::SettingOwner {
 public:
  VideoSettings() : SettingOwner("larecomp") {}

  REX_SETTING(std::string, display_gamma, "tv", "Display gamma ramp. tv: the console's for an HDTV (BT.709), as the game ships. pc: sRGB, "
    "for PC monitors, with brighter shadows. Live.", rex::Allowed("tv", "pc"));

};

inline larecomp::StaticImmortal<VideoSettings> g_video_storage;
inline constexpr VideoSettings& g_video = g_video_storage.value;

constinit inline auto& display_gamma = g_video.display_gamma;

}  // namespace larecomp::settings
