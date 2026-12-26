#pragma once
// Pure ownership decisions for the full map's mouse cursor (map_mouse.cpp), so the
// rules can be checked without the game.

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace larecomp::mapmouse {

// Raw pad 0 button bits the game builds at 0x82905388 + 8: up/down/left/right.
inline constexpr uint32_t kPadNavMask = 0x1000u | 0x4000u | 0x8000u | 0x2000u;
// sub_8260C6D8(&x, &y, 0.2): the map's own deadzone on both stick pairs.
inline constexpr float kStickDeadzone = 0.2f;

inline bool MapStickOutsideDeadzone(float x, float y) {
  return x * x + y * y > kStickDeadzone * kStickDeadzone;
}

// A navigation key, a pad d-pad press or a stick outside its deadzone takes the
// selection back from the mouse. Accept, Back and the zoom keys are not in this set.
inline bool MapNavTakesSelection(bool nav_key, uint32_t pad_buttons, float cursor_x, float cursor_y,
                                 float view_x = 0.0f, float view_y = 0.0f) {
  return nav_key || (pad_buttons & kPadNavMask) != 0 || MapStickOutsideDeadzone(cursor_x, cursor_y) ||
         MapStickOutsideDeadzone(view_x, view_y);
}

// Last input wins: mouse motion/wheel claims the pointer; navigation input clears it.
inline bool MapOwnershipAfter(bool owned, bool mouse_claimed, bool nav_claimed) {
  if (nav_claimed) return false;
  if (mouse_claimed) return true;
  return owned;
}


// ---- panning with the keyboard ------------------------------------------------------------------------------------------------------------

// The letters that pan the full map, as virtual keys, in the order up, down, left, right. The arrow keys keep changing the target.
inline constexpr std::array<uint8_t, 4> kMapPanKeys{'W', 'S', 'A', 'D'};

// Which of them pan. A letter the player has given another job on the map keeps that job: any other menu key, the map key, another
// direction than its own, or its own direction when it is the only key for it (nothing else would change the target that way). `directions` are the menu's up, down, left and right keys; `others` every other key the map listens to.
inline std::array<bool, 4> MapPanLetters(const std::array<std::vector<uint8_t>, 4>& directions, const std::vector<uint8_t>& others) {
  auto has = [](const std::vector<uint8_t>& keys, uint8_t vk) { return std::find(keys.begin(), keys.end(), vk) != keys.end(); };
  std::array<bool, 4> pans{};
  for (size_t i = 0; i < pans.size(); ++i) {
    pans[i] = !has(others, kMapPanKeys[i]);
    for (size_t d = 0; d < directions.size(); ++d)
      if (has(directions[d], kMapPanKeys[i]) && (d != i || directions[d].size() == 1)) pans[i] = false;
  }
  return pans;
}

// The stick the held letters stand for, as far out as a pad's stick goes: a diagonal stays on the circle. Opposite letters cancel. Up is +Y.
struct MapPanStick {
  int16_t x = 0, y = 0;
};
inline MapPanStick MapPanStickFor(bool up, bool down, bool left, bool right) {
  const int dx = int(right) - int(left), dy = int(up) - int(down);
  const int full = dx != 0 && dy != 0 ? 23170 : 32767;
  return {static_cast<int16_t>(dx * full), static_cast<int16_t>(dy * full)};
}

// A letter already held when the map starts taking input (gas, on the way in) does not pan until it has been released.
class MapPanArm {
 public:
  std::array<bool, 4> Step(bool map_active, const std::array<bool, 4>& held) {
    std::array<bool, 4> out{};
    for (size_t i = 0; i < out.size(); ++i) {
      if (!held[i]) stale_[i] = false;
      else if (map_active && !was_active_) stale_[i] = true;
      out[i] = map_active && held[i] && !stale_[i];
    }
    was_active_ = map_active;
    return out;
  }

 private:
  std::array<bool, 4> stale_{};
  bool was_active_ = false;
};

// The keys' own stick must not take the selection from the mouse. The game's stick values are a tick old, so the sticks stay ignored for a
// few ticks after the keys are released.
class MapKeyPanTail {
 public:
  static constexpr int kTicks = 4;
  bool Step(bool panning) {
    if (panning) left_ = kTicks;
    else if (left_ > 0) --left_;
    return left_ > 0;
  }

 private:
  int left_ = 0;
};

// The part of the picture the cursor is held in: the whole frame less a rim of the cursor ring's own radius, so all of it stays on screen. The pointer is in the frame's own
// pixels. The rim and the edge band below are parts of the frame's HEIGHT, the same in pixels across and down whatever the aspect ratio is.
inline constexpr float kMapCursorRim = 0.045f;
inline constexpr float kMapEdgeBand = 0.04f;

struct MapPoint {
  int32_t x = 0, y = 0;
};
inline MapPoint MapVisiblePointer(int32_t x, int32_t y, uint32_t width, uint32_t height) {
  const int32_t w = int32_t(width), h = int32_t(height);
  const int32_t rim = std::min(int32_t(float(h) * kMapCursorRim), std::max(0, (std::min(w, h) - 1) / 2));
  return {std::clamp(x, rim, std::max(rim, w - 1 - rim)), std::clamp(y, rim, std::max(rim, h - 1 - rim))};
}

// Which way a pointer at the frame's edge pans the map, as a direction of length 1 (a corner is diagonal) or 0. +x is right, +z is down the screen.
struct MapPanDir {
  float x = 0.0f, z = 0.0f;
};
inline MapPanDir MapEdgePan(int32_t x, int32_t y, uint32_t width, uint32_t height) {
  const int32_t w = int32_t(width), h = int32_t(height);
  const int32_t band = std::max(1, int32_t(float(h) * kMapEdgeBand));
  const float dx = float(int(x >= w - band) - int(x < band));
  const float dz = float(int(y >= h - band) - int(y < band));
  const float scale = dx != 0.0f && dz != 0.0f ? 0.70710678f : 1.0f;
  return {dx * scale, dz * scale};
}

// The edge only pans while the mouse drives the map and is really there: a window without focus, a pointer that has left it or rests in a black bar beside
// the picture, and an overlay in front all leave a position at the edge that nobody is holding. So does a position from before the map opened.
inline bool MapEdgePanAllowed(bool mouse_drives, bool moved_on_map, bool focused, bool pointer_in_window, bool pointer_in_picture, bool overlay_up) {
  return mouse_drives && moved_on_map && focused && pointer_in_window && pointer_in_picture && !overlay_up;
}

// What the mouse did that belongs to the map. The counts run on every screen: what they held while the map was closed is not the map's, or the click that
// opened it would select something and the mouse would take a map opened with a key.
struct MapMouseNews {
  bool event = false;         // anything at all since the last tick: it claims the map
  bool moved_on_map = false;  // the pointer has moved since the map opened
  bool click = false;         // a left click for the map
};
class MapMouseSinceOpen {
 public:
  // Every frame the map is not on screen.
  void Closed(uint64_t events, uint64_t motions, uint32_t clicks, uint32_t focus_gains) {
    events_ = events;
    motions_ = opened_motions_ = motions;
    clicks_ = clicks;
    focus_gains_ = focus_gains;
    was_focused_ = true;
  }
  // Every tick of the map. The click that brings the window to the front only does that.
  MapMouseNews Step(uint64_t events, uint64_t motions, uint32_t clicks, uint32_t focus_gains, bool focused) {
    MapMouseNews news;
    news.event = events != events_;
    news.moved_on_map = motions != opened_motions_;
    news.click = clicks != clicks_ && focused && was_focused_ && focus_gains == focus_gains_;
    events_ = events;
    motions_ = motions;
    clicks_ = clicks;
    focus_gains_ = focus_gains;
    was_focused_ = focused;
    return news;
  }

 private:
  uint64_t events_ = 0, motions_ = 0, opened_motions_ = 0;
  uint32_t clicks_ = 0, focus_gains_ = 0;
  bool was_focused_ = true;
};

// Whether a point of the map's plane is in the view whose picture corners fall on the plane at `corners`, given in order round the picture.
struct MapWorldPoint {
  float x = 0.0f, z = 0.0f;
};
inline bool MapInView(const MapWorldPoint& p, const std::array<MapWorldPoint, 4>& corners) {
  int left = 0, right = 0;
  for (size_t i = 0; i < corners.size(); ++i) {
    const MapWorldPoint &a = corners[i], &b = corners[(i + 1) % corners.size()];
    const float side = (b.x - a.x) * (p.z - a.z) - (b.z - a.z) * (p.x - a.x);
    left += side > 0.0f;
    right += side < 0.0f;
  }
  return left == 0 || right == 0;
}

// How far one tick pans, on one axis: the game's own rule for a stick held all the way (25 times the map's cursor speed, per second), by the tick's time.
inline float MapPanDistance(float direction, float cursor_speed, float seconds) {
  return direction * cursor_speed * 25.0f * seconds;
}

// The cursor speed the pan above takes. The game keeps it for its cursor, and nothing says it is filled in on a map without one: a value that can't be a
// speed at this height gives way to one about as fast as the game's at the same zoom.
inline float MapPanSpeed(float cursor_speed, float camera_height) {
  const float height = camera_height > 0.0f ? camera_height : 0.0f;
  return cursor_speed > 0.0f && cursor_speed * 25.0f <= height * 10.0f ? cursor_speed : height * 0.024f;
}

// A tick's cursor steps are bounded, so after a jump of the pointer the cursor can be short of it. It goes on while it gets closer; one held by the
// map's border does not.
inline bool MapCursorStillBehind(float distance_before, float distance_after) {
  return distance_after > 1.0f && distance_after < distance_before - 0.5f;
}

// The hover tick sounds when the cursor comes onto a target, not again while it stays on it. `target` is 0 for none.
class MapHoverTick {
 public:
  bool Step(uint64_t target) {
    const bool fresh = target != 0 && target != last_;
    last_ = target;
    return fresh;
  }
  void Reset() { last_ = 0; }

 private:
  uint64_t last_ = 0;
};

// A left click is the pad's A, on a map that is listening to the mouse. A player who has put the left button on a menu key already has their press.
inline bool MapClickAccepts(bool map_takes_mouse, bool focused, bool overlay_up, bool button_bound_elsewhere) {
  return map_takes_mouse && focused && !overlay_up && !button_bound_elsewhere;
}

// The GPS map opened during a race takes input and draws no cursor. What the map takes: its view (pan, zoom, edge
// pan and the keys), and its cursor (hover and click).
struct MapTakes {
  bool view = false;
  bool cursor = false;
};

// A map without a cursor never writes its view stick and leaves its cursor at the camera: the stick reads as let go,
// and the pointer is taken to the ground instead of the cursor's height.
inline float MapViewAxis(bool cursor, float value) { return cursor ? value : 0.0f; }
inline float MapPlaneHeight(bool cursor, float cursor_y) { return cursor ? cursor_y : 0.0f; }

// Map ticks without a cursor before the map counts as one that has none; an opening map raises its cursor later than
// its input.
inline constexpr uint32_t kMapCursorlessTicks = 30;

// A cursor taken away from a map that had one means something is in front of the map (the Active Missions list), and
// the map takes nothing until the cursor is back. A map that never had one keeps its view.
class MapGate {
 public:
  MapTakes Step(bool input_enabled, bool cursor_active, bool screen_active) {
    if (!input_enabled || !screen_active) {
      Closed();
      return {};
    }
    if (cursor_active) {
      had_cursor_ = true;
      return {true, true};
    }
    if (had_cursor_) return {};
    if (ticks_without_ < kMapCursorlessTicks) {
      ++ticks_without_;
      return {};
    }
    return {true, false};
  }

  void Closed() {
    had_cursor_ = false;
    ticks_without_ = 0;
  }

 private:
  bool had_cursor_ = false;
  uint32_t ticks_without_ = 0;
};

}  // namespace larecomp::mapmouse
