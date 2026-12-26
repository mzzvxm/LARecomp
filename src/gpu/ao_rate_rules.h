#pragma once

#include <cstdint>

namespace mcla::gpu::ao_rate {
using uint = uint32_t;
#include "hlsl/ao_rate_rules.hlsli"

constexpr uint32_t kFilter = 1u << 23;
constexpr uint32_t kTraceGuide = 1u << 24;
constexpr uint32_t kThinApply = 1u << 31;
constexpr uint32_t kGrid = 1u << 26;
constexpr uint32_t kPhaseShift = 27;
constexpr uint32_t kPreviousPhaseShift = 29;
constexpr uint32_t kMaxAge = kAoAgeRadix - 1;

// Decide which depth sample grid the screen-space AO uses this frame: the centred one, unless the diagnostic setting
// (mcla_gpu_ao_rotating_grid) asks for the rotating one. The rotating grid takes another of the four depth samples each
// frame, and on thin cutouts (a tuft of grass) the accumulation did not even that out: they flickered in a four-frame cycle.
constexpr bool RotatingGrid(bool wanted, bool cheap, bool low, bool ray_traced, bool external_depth) {
  return wanted && cheap && low && !ray_traced && !external_depth;
}

// A half-size contact pass needs centred depth even while AO rotates its samples.
constexpr bool SeparateContactDepth(bool rotating, bool contact, bool contact_full) {
  return rotating && contact && !contact_full;
}

constexpr uint32_t GridFlags(uint32_t phase) {
  return kGrid | (phase << kPhaseShift);
}
}  // namespace mcla::gpu::ao_rate
