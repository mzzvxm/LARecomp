#ifndef LARECOMP_TEMPORAL_MV_RULES_HLSLI
#define LARECOMP_TEMPORAL_MV_RULES_HLSLI

// The temporal passes' rules for vehicle pixels (temporal_mv_ps.hlsl, temporal_fg_depth_ps.hlsl),
// shared with the host test (temporal_mv_rules_test.cpp).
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

// The depth frame generation is given. It rebuilds the previous frame's depth from this frame's, moved
// by the vectors: ground that came towards the camera is then nearer than it was, nearer than the car
// that hid it behind and below, so the generation takes the car's picture from the previous frame for
// the ground uncovered there (a second car under the car). A vehicle that stays on the screen beside
// such ground therefore says it is nearer than it is. Only between 2 and 10 m: the chase cameras' car,
// never the cockpit's cabin and not traffic far ahead. `depth` is 1 near, 0 far: near / metres.
TEMPORAL_MV_RULE float FrameGenerationDepth(float depth, bool vehicle, float mx, float my, float guard, float near_plane) {
  const bool stays = abs(mx) < guard && abs(my) < guard;
  const bool in_range = depth > near_plane / 10.0f && depth < near_plane / 2.0f;
  return vehicle && stays && in_range ? depth * 4.0f : depth;
}

#ifdef __cplusplus
}  // namespace mcla::gpu::temporal_mv
#endif
#undef TEMPORAL_MV_RULE
#endif
