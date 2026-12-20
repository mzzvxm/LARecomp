#pragma once

#include <cstddef>
#include <cstdint>

namespace larecomp::prompts {

// The export entry, when available, is inserted before Rotate.
inline constexpr std::size_t PhotoRotatePairIndex(bool with_export) { return with_export ? 4 : 3; }

// Use a prompt-bar shoulder frame while it contains mouse art. Restore it when
// the input device or screen changes.
class PhotoMouseSlot {
 public:
  template <typename Paint, typename Restore>
  uint32_t Select(bool photo, bool keyboard, bool enabled, bool ready, Paint paint, Restore restore) {
    if (photo && keyboard && enabled && ready && paint()) {
      borrowed_ = true;
      return 5;
    }
    if (borrowed_ && restore()) borrowed_ = false;
    return 15;
  }

  bool Reserved(int slot) const { return borrowed_ && slot == 3; }

 private:
  bool borrowed_ = false;
};

}  // namespace larecomp::prompts
