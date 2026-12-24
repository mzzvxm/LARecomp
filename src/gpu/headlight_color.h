#pragma once
// ===========================================================================
// MCLA GPU renderer -- the colour of a headlight beam, from the colour the game draws the car's lamp with
// ===========================================================================
// The game keeps a colour for each of a car's lamp kinds (light_points.h kObjectColors): its glow draws with it, and the player picks it for the headlights in the
// garage. The beam takes its hue from that colour and keeps the brightness the stock beam has:
//   - a white or grey lamp, whatever its brightness, gives kBeam exactly (the look the beam was tuned with): cars have their own warm and cool whites, and
//     those tint the beam by as much as they differ from white;
//   - the colour multiplies kBeam channel by channel, is kept from going fully saturated (kFloor: a pure blue lamp would otherwise light nothing but blue,
//     at a sixteenth of the brightness), and is scaled back to kBeam's luminance, with no channel above kMostChannel.
// Pure: headlight_rig_test.cpp checks it.
// ===========================================================================

#include <algorithm>
#include <cmath>

namespace mcla::gpu::headlight_color {

inline constexpr float kBeam[3] = {1.0f, 0.93f, 0.78f};  // the beam of a white lamp
inline constexpr float kFloor = 0.25f;                   // the least share of the strongest channel another channel keeps
inline constexpr float kMostChannel = 2.5f;              // no channel above this (a saturated colour is then somewhat dimmer than the stock beam)

inline float Luminance(const float c[3]) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

// `lamp` is the game's colour (read only when `known`); `out` the beam's colour before the strength and the fade.
inline void BeamColor(const float lamp[3], bool known, float out[3]) {
  float hue[3] = {};
  float most = 0.0f;
  if (known) {
    for (int i = 0; i < 3; ++i) {
      hue[i] = std::isfinite(lamp[i]) ? std::max(lamp[i], 0.0f) : 0.0f;
      most = std::max(most, hue[i]);
    }
  }
  if (!(most > 0.02f)) {
    std::copy(kBeam, kBeam + 3, out);
    return;
  }
  for (int i = 0; i < 3; ++i) {
    out[i] = kBeam[i] * (kFloor + (1.0f - kFloor) * (hue[i] / most));
  }
  float gain = Luminance(kBeam) / Luminance(out);
  gain = std::min(gain, kMostChannel / std::max({out[0], out[1], out[2]}));
  for (int i = 0; i < 3; ++i) {
    out[i] *= gain;
  }
}

}  // namespace mcla::gpu::headlight_color
