#pragma once
// ===========================================================================
// MCLA GPU renderer -- the game's large depth offsets
// ===========================================================================
// The game draws the cockpit with a constant polygon offset of 0.275 on its
// float24 depth buffer, which the host keeps as D32 float. A host constant
// depth bias on a float buffer counts steps of 2^(e-23), e the exponent of the
// largest depth in the primitive: the same number then moves one triangle twice
// as far as its neighbour as soon as their nearest corners lie on two sides of
// a power of two, and a surface behind another comes out in front of it (the
// cockpit's dials vanished behind their own backing as the camera swayed).
//
// A large offset is therefore not given to the host as a depth bias. It moves
// the near end of the draw's viewport depth range instead: every primitive by
// the same rule, a depth d to k + (1 - k) d. Clipping is in clip space and does
// not change, no pipeline is added, and every pass that draws with the draw's
// viewport agrees.
//
// The size is the one the host already gave the cockpit's dashboard: a
// primitive whose largest depth is in [1/16, 1/8) got offset / 8. The range
// holds that exactly at the middle of the band (3/32).
//
// Small offsets (decals, road markings) and the unorm24 buffer's (the shadow
// maps) stay host depth biases, as before.
//
// Threading: pure functions.
// ===========================================================================

#include <cstdint>

namespace mcla::gpu::depth_offset {

// In guest depth units. The game's offsets are 0.275 (the cockpit) or at most
// 0.00001 in magnitude (everything else on the float buffer).
inline constexpr float kLargeOffset = 1.0f / 64.0f;
// kLargeOffset as the host's integer bias for a float24 buffer (offset x 2^24).
inline constexpr int32_t kLargeConstant = 1 << 18;
// The depth at which the range moves a draw by exactly offset / 8.
inline constexpr float kReferenceDepth = 3.0f / 32.0f;

// Only positive offsets: the game has no large negative one, and a range cannot start below 0.
inline bool IsLarge(bool float24_depth, float guest_offset) {
  return float24_depth && guest_offset >= kLargeOffset;
}

// The share k of the depth range a large offset takes off its near-zero end.
inline float RangeShift(float guest_offset) {
  const float k = guest_offset / 8.0f / (1.0f - kReferenceDepth);
  return k < 0.5f ? k : 0.5f;
}

// The new minDepth of a viewport of range [min_depth, max_depth].
inline float ShiftedMinDepth(float min_depth, float max_depth, float range_shift) {
  return min_depth + (max_depth - min_depth) * range_shift;
}

}  // namespace mcla::gpu::depth_offset
