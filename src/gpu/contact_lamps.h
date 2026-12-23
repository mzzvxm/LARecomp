#pragma once
// ===========================================================================
// MCLA GPU renderer -- the lamps the contact shadows know about (pure)
// ===========================================================================
// The apply takes the sun's share of a pixel's light away where the sun is blocked: sun / (ambient + sun) from the game's two
// light constants. Where headlights also light the pixel, their light is in the colour already, and that share
// takes part of it away too (at dusk a car's shadow across a road lit by headlights came out teal). The share is
// sun / (ambient + sun + lamps) there, so the apply needs the lamps: the cars' headlights, written each frame into rows of the
// small image the car sun lookup lives in, and evaluated with the same laws the renderer lights with (hlsl/light_laws.hlsli).
// A lamp's own shadow is not known here, so in the overlap of a lamp's shadow and the sun's the sun's is drawn a little light.
// Street lamps are left out: the game's whole list, counted here, lights road the game does not light, and the shadows there fade.
//
// The image (4 texels a row): row 0 the car sun lookup as before; row 1 the camera's right, up and forward in the world (three
// texels), then from row 2 two rows a lamp: (position relative to the camera, range), (direction, cos outer), (colour, cos inner);
// then (law, the law's number, the headlight shoulder, 0). The fourth texel of a row is (1, 0, 0, 0) where the row was written.
// ===========================================================================

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "light_frame.h"

namespace mcla::gpu::contact_lamps {

inline constexpr uint32_t kMaxLamps = 12;
inline constexpr uint32_t kBasisRow = 1;
inline constexpr uint32_t kFirstLampRow = 2;
inline constexpr uint32_t kRows = kFirstLampRow + 2 * kMaxLamps;
// The bit of the apply's shape.w (whose other bits are the two lights' colours, contact_trace.h kChromaMarker) that says the
// image holds lamps.
inline constexpr uint32_t kApplyLampsBit = 0x80000000u;
// Metres ahead of the camera the lamps are ranked from: contact shadows are a matter of the near ground.
inline constexpr float kAnchorAhead = 12.0f;

using Row = std::array<float, 12>;  // the three written texels of an image row

// What a lamp is worth at `anchor`: its light there by distance alone (no cone), 0 where it does not reach within `slack`.
inline float Score(const larecomp::gpu::Light& l, const float anchor[3]) {
  float d2 = 0.0f;
  for (int i = 0; i < 3; ++i) d2 += (l.pos[i] - anchor[i]) * (l.pos[i] - anchor[i]);
  constexpr float slack = 30.0f;
  const float reach = l.range + slack;
  if (!(l.range > 0.0f) || d2 > reach * reach) return 0.0f;
  const float luma = 0.2126f * l.color[0] + 0.7152f * l.color[1] + 0.0722f * l.color[2];
  const float headlight = l.law == larecomp::gpu::LightLaw::kHeadlight ? 1.0e6f : 1.0f;  // the cars' beams first
  return luma > 0.0f ? headlight * luma / std::max(d2, 25.0f) : 0.0f;
}

struct Set {
  struct Entry {
    larecomp::gpu::GpuLight light;
    float score = 0.0f;
  };
  std::array<Entry, kMaxLamps> entries{};
  uint32_t count = 0;

  // Keeps the kMaxLamps best.
  void Add(const larecomp::gpu::GpuLight& light, float score) {
    if (!(score > 0.0f)) return;
    if (count < kMaxLamps) {
      entries[count++] = {light, score};
      return;
    }
    auto* worst = &entries[0];
    for (auto& e : entries) {
      if (e.score < worst->score) worst = &e;
    }
    if (score > worst->score) *worst = {light, score};
  }
};

// The two image rows of one lamp, its position made relative to the camera.
inline void LampRows(const larecomp::gpu::GpuLight& g, const float camera[3], Row* first, Row* second) {
  *first = {g.row0[0] - camera[0], g.row0[1] - camera[1], g.row0[2] - camera[2], g.row0[3],
            g.row1[0], g.row1[1], g.row1[2], g.row1[3],
            g.row2[0], g.row2[1], g.row2[2], g.row2[3]};
  const float law = float((g.packed0 >> larecomp::gpu::kGpuLawShift) & larecomp::gpu::kGpuLawMask);
  const float shoulder = float((g.packed0 >> (larecomp::gpu::kGpuFlagsShift + 4)) & 7u);
  *second = {law, g.law_a, shoulder, 0.0f, 0, 0, 0, 0, 0, 0, 0, 0};
}

}  // namespace mcla::gpu::contact_lamps
