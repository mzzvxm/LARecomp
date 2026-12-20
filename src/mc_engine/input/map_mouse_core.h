#pragma once
// Pure ownership decisions for the full map's mouse cursor (map_mouse.cpp), so the
// rules can be checked without the game.

#include <cstdint>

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

}  // namespace larecomp::mapmouse
