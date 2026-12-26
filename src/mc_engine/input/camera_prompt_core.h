#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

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

// A direction already down when the editor's page changes (a tab, a box closing, the editor opening) does
// nothing on the new page until it is pressed again. One bit a direction.
struct FreshHold {
  uint8_t blocked = 0;
  uint8_t Step(uint8_t held, bool new_page) {
    if (new_page) blocked = held;
    blocked &= held;
    return static_cast<uint8_t>(held & ~blocked);
  }
};

// The camera's height moves only while the d-pad is held: a page key holds it for as long as it is down, and
// a wheel notch for a moment. Notches in one direction add up; the other direction takes over at once.
inline constexpr int64_t kCameraNotchMs = 300;
inline constexpr int64_t kCameraNotchCapMs = 900;
struct CameraHeightHold {
  int64_t until = 0;
  int direction = 0;  // +1 up, -1 down
  void Notch(int dir, int64_t now) {
    if (dir != direction || until < now) until = now;
    direction = dir;
    until = std::min(until + kCameraNotchMs, now + kCameraNotchCapMs);
  }
  // What the d-pad is now, the keys first.
  int At(bool up_key, bool down_key, int64_t now) const {
    if (up_key != down_key) return up_key ? 1 : -1;
    return now < until ? direction : 0;
  }
};

// The pages of the garage's vinyl editor the keyboard does more on than in another menu: a layer or a group being
// edited, the shape list, and the layer list.
enum class VinylPage : uint8_t { None, Edit, Shapes, Layers };

// Where the page keys and the wheel hold the d-pad, which raises and lowers the camera.
inline bool VinylCameraHeld(VinylPage page) { return page == VinylPage::Edit || page == VinylPage::Shapes; }
// The layer list marks a layer with a press of the left stick, which no menu key is.
inline bool VinylStickPressed(VinylPage page, bool key_held) { return page == VinylPage::Layers && key_held; }

// The game misses a stick press that is up for 250 ms or less and takes one of 400 ms, so a tap of the key is
// stretched. Each press keeps the stick down for at least this long and for this many of the game's pad reads,
// then lets it up for long enough to be seen, so that a second quick tap counts as a second press.
inline constexpr int64_t kStickPressMs = 450;
inline constexpr int kStickPressReads = 8;
inline constexpr int64_t kStickReleaseMs = 100;
inline constexpr int kStickReleaseReads = 3;

class StickPressHold {
public:
    // The keyboard's side, once a poll. `order` changes with every new press of the key and is 0 while it is up.
    void Key(bool held, uint64_t order) {
        held_ = held;
        if (held && order != order_) {
            order_ = order;
            if (waiting_ < 4) ++waiting_;
        }
    }
    // The game's side, once a pad read: is the stick pressed in this one?
    bool Read(int64_t now_ms) {
        if (phase_ == Phase::Up && reads_ >= kStickReleaseReads && now_ms - since_ >= kStickReleaseMs) phase_ = Phase::Idle;
        if (phase_ == Phase::Idle) {
            if (!waiting_) return false;
            --waiting_;
            phase_ = Phase::Down;
            since_ = now_ms;
            reads_ = 0;
        } else if (phase_ == Phase::Down && reads_ >= kStickPressReads && now_ms - since_ >= kStickPressMs && (!held_ || waiting_)) {
            finished_reads_ = reads_;
            finished_ms_ = now_ms - since_;
            phase_ = Phase::Up;
            since_ = now_ms;
            reads_ = 0;
        }
        ++reads_;
        return phase_ == Phase::Down;
    }
    // The press that ended last: how many reads saw it and how long it was down. True once for each.
    bool TakeFinished(int& reads, int64_t& ms) {
        if (!finished_reads_) return false;
        reads = finished_reads_;
        ms = finished_ms_;
        finished_reads_ = 0;
        return true;
    }
    // The page was left: nothing is down and nothing waits. A key still held does not count again.
    void Drop() {
        waiting_ = 0;
        phase_ = Phase::Idle;
        held_ = false;
    }

private:
    enum class Phase : uint8_t { Idle, Down, Up };
    Phase phase_ = Phase::Idle;
    bool held_ = false;
    uint64_t order_ = 0;
    int waiting_ = 0, reads_ = 0, finished_reads_ = 0;
    int64_t since_ = 0, finished_ms_ = 0;
};

// The vinyl editor moves, sizes, turns and skews a vinyl with the left stick only (the d-pad there raises
// and lowers the camera), so the keys that move around the menus are that stick while a vinyl is edited.
// A new press pushes the stick part of the way, for placing a vinyl exactly, and it reaches the end while
// the key stays down.
inline constexpr float kVinylTapPush = 0.6f;
inline constexpr float kVinylFullPushSeconds = 0.75f;
inline void VinylStickAxes(bool left, bool right, bool up, bool down, float held_seconds, int16_t& x, int16_t& y) {
    PhotoPanAxes(left, right, up, down, x, y);
    const float t = std::clamp(held_seconds / kVinylFullPushSeconds, 0.0f, 1.0f);
    const float push = kVinylTapPush + (1.0f - kVinylTapPush) * t;
    x = static_cast<int16_t>(x * push);
    y = static_cast<int16_t>(y * push);
}

// Photo mode zooms in with the right trigger and out with the left. The menu
// trigger keys are mapped so the left-trigger key (Page Up by default) zooms
// in and the right-trigger key (Page Down) zooms out, only while photo mode is
// in front; other screens keep the left/right trigger meanings unchanged.
inline int PhotoKeyZoom(bool left_trigger_key, bool right_trigger_key) {
  return (left_trigger_key ? 1 : 0) - (right_trigger_key ? 1 : 0);
}

// Only the old default pair (Page Up / Page Down) is swapped in photo mode; a
// player's rebound trigger keys keep their original trigger meanings and are
// left to the menu mapper. Pan keys are always suppressed while photo is up.
struct PhotoKeyRouting {
  bool swap_default_zoom = false;
  bool suppress_pan_nav = true;
  bool suppress_zoom_nav = false;
};
enum class PhotoNavKey { None, Pan, ZoomTrigger };

// Uses the parsed key lists the game itself binds (VK codes; PageUp 0x21, PageDown 0x22): exactly one key
// each, both old defaults. Any other parsed list is a player's rebound choice and stays untouched.
inline PhotoKeyRouting PhotoKeyRoutingForLists(const std::vector<uint8_t>& lt, const std::vector<uint8_t>& rt) {
  const bool old_defaults = lt.size() == 1 && lt[0] == 0x21u && rt.size() == 1 && rt[0] == 0x22u;
  return {old_defaults, true, old_defaults};
}
inline bool PhotoSuppressesNav(bool photo_front, PhotoNavKey key, const PhotoKeyRouting& routing) {
  if (!photo_front) return false;
  if (key == PhotoNavKey::Pan) return routing.suppress_pan_nav;
  if (key == PhotoNavKey::ZoomTrigger) return routing.suppress_zoom_nav;
  return false;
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
