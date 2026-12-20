#pragma once

#include <cstddef>
#include <cstdint>

namespace larecomp::prompts {

// The export entry, when available, is inserted before Rotate.
inline constexpr std::size_t PhotoRotatePairIndex(bool with_export) { return with_export ? 4 : 3; }
inline constexpr std::size_t PhotoZoomPairIndex(bool with_export) { return PhotoRotatePairIndex(with_export) + 1; }

struct PhotoMouseIcons {
  uint32_t rotate = 15;
  uint32_t zoom = 0;  // zero keeps the game's original Zoom In/Out prompt
};

// Use a prompt-bar shoulder frame while it contains mouse art. Restore it when
// the input device or screen changes.
class PhotoMouseSlot {
 public:
  template <typename Paint, typename Restore>
  PhotoMouseIcons Select(bool photo, bool keyboard, bool enabled, bool ready, Paint paint, Restore restore) {
    if (photo && keyboard && ready) {
      if (borrowed_ && drag_ && !enabled) restore();
      if (paint(enabled)) {
        borrowed_ = true;
        drag_ = enabled;
        return {enabled ? 5u : 15u, 6};
      }
      // A partial paint must not leave a shoulder showing the wrong art.
      restore();
      borrowed_ = false;
      drag_ = false;
      return {};
    }
    if (borrowed_ && restore()) borrowed_ = false;
    drag_ = false;
    return {};
  }

  bool Reserved(int slot) const { return borrowed_ && slot == 3; }

 private:
  bool borrowed_ = false;
  bool drag_ = false;
};

}  // namespace larecomp::prompts
