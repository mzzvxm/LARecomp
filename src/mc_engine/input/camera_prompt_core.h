#pragma once

#include <cstddef>
#include <cstdint>

namespace larecomp::prompts {

// The export entry, when available, is inserted before Rotate.
inline constexpr std::size_t PhotoRotatePairIndex(bool with_export) { return with_export ? 4 : 3; }
inline constexpr std::size_t PhotoZoomPairIndex(bool with_export) { return PhotoRotatePairIndex(with_export) + 1; }
inline constexpr std::size_t PhotoPanPairIndex(bool with_export) { return PhotoRotatePairIndex(with_export) + 2; }

// Photo mode pans with the left stick (both axes). The menu navigation keys
// (kb_ui_left/right/up/down) drive it while photo mode is in front.
inline void PhotoPanAxes(bool left, bool right, bool up, bool down, int16_t& x, int16_t& y) {
  x = right == left ? 0 : (right ? 32767 : -32767);
  y = up == down ? 0 : (up ? 32767 : -32767);
}

// Photo mode zooms in with the right trigger and out with the left. The menu
// trigger keys are mapped so the left-trigger key (Page Up by default) zooms
// in and the right-trigger key (Page Down) zooms out, only while photo mode is
// in front; other screens keep the left/right trigger meanings unchanged.
inline int PhotoKeyZoom(bool left_trigger_key, bool right_trigger_key) {
  return (left_trigger_key ? 1 : 0) - (right_trigger_key ? 1 : 0);
}

struct PhotoMouseIcons {
  uint32_t rotate = 15;
  uint32_t zoom = 0;  // zero keeps the game's original Zoom In/Out prompt
  uint32_t pan = 0;   // zero keeps the game's original Pan prompt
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
        return {enabled ? 5u : 15u, 6, 7};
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

 private:
  bool borrowed_ = false;
  bool drag_ = false;
};

}  // namespace larecomp::prompts
