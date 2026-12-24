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

}  // namespace larecomp::mapmouse
