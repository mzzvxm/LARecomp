#pragma once

#include "online_platform.h"
#include "settings/larecomp_settings.h"

namespace larecomp {
inline bool OnlineEnabled() {
  return kOnlineAvailable && cvar::GetFlagByName("mcla_online_enable") == "true";
}
}  // namespace larecomp
