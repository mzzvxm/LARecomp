#ifndef LARECOMP_TEMPORAL_MV_RULES_HLSLI
#define LARECOMP_TEMPORAL_MV_RULES_HLSLI

// The motion vector pass's rule for a vehicle's own vector (temporal_mv_ps.hlsl), shared with the host
// test (temporal_mv_rules_test.cpp).
#ifdef __cplusplus
#include <cmath>
namespace mcla::gpu::temporal_mv {
using std::abs;
#define TEMPORAL_MV_RULE inline
#else
#define TEMPORAL_MV_RULE static
#endif

// (kx, ky): the vehicle's vector. (cx, cy): the camera's, what the pixel would have if it stood still in
// the world. Both in render pixels. A car placed or teleported in the frame holds a garbage matrix, whose
// vector is far from both "stayed where it was on the screen" and "moved like the world"; either of the
// two is real motion. The first matters at speed: the player's car and cabin stand still on the screen
// while the world's vector there is far longer than the guard.
TEMPORAL_MV_RULE bool VehicleVectorUsable(float kx, float ky, float cx, float cy, float guard) {
  const bool on_screen = abs(kx) < guard && abs(ky) < guard;
  const bool with_world = abs(kx - cx) < guard && abs(ky - cy) < guard;
  return on_screen || with_world;
}

#ifdef __cplusplus
}  // namespace mcla::gpu::temporal_mv
#endif
#undef TEMPORAL_MV_RULE
#endif
