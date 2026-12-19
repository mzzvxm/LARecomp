#pragma once

#include "mod_session.h"
#include "settings/larecomp_settings.h"

namespace larecomp::mods {

// Only the launching command can select this one-session mode.
inline bool WithoutMods() {
  return IsOneShot(settings::play_without_mods.Get(),
                   cvar::GetFlagSource("play_without_mods") == cvar::Source::kCommandLine);
}

}  // namespace larecomp::mods
