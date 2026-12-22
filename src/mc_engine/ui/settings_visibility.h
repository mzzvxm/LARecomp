#pragma once

#include "settings/larecomp_settings.h"

namespace mcla::ui {

inline int VinylLayerRowCount() {
  return larecomp::settings::extra_vinyl_layers.Get() ? 1 : 0;
}

// F4 normally lists debug settings too. Keep launch-only switches and
// the Extras opt-out out of the panel regardless of its other filters.
inline bool ShouldShow(const larecomp::cvar::FlagEntry& entry,
                       bool (*matches_filters)(const larecomp::cvar::FlagEntry&)) {
  if (entry.name == "play_without_mods" || entry.name == "extra_vinyl_layers") return false;
  return matches_filters(entry);
}

struct FormRebuilds {
  int display = 4;
  int extras = 1;

  bool Take(bool is_extras) {
    int& remaining = is_extras ? extras : display;
    if (!remaining) return false;
    --remaining;
    return true;
  }
};

}  // namespace mcla::ui
