// The motion vector pass's vehicle rule (hlsl/temporal_mv_rules.hlsli).
#include <cstdio>
#include <limits>

#include "hlsl/temporal_mv_rules.hlsli"

using mcla::gpu::temporal_mv::FrameGenerationDepth;
using mcla::gpu::temporal_mv::IsOwnCar;
using mcla::gpu::temporal_mv::VehicleVectorUsable;

int main() {
  int failed = 0, checks = 0;
  const auto check = [&](bool ok, const char* what) {
    ++checks;
    if (!ok) {
      ++failed;
      std::printf("failed: %s\n", what);
    }
  };
  constexpr float g = 120.0f;  // a quarter of 480 lines
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  // The player's car or cabin at speed: still on the screen, the world there moves far.
  check(VehicleVectorUsable(0, 0, 400, 0, g), "cabin beside a fast world");
  check(VehicleVectorUsable(1, -2, -300, 250, g), "cabin in a turn");
  check(VehicleVectorUsable(0, 0, 0, -500, g), "car over a fast near road");
  // Another car that moves on the screen but mostly like the world around it.
  check(VehicleVectorUsable(300, 0, 340, 0, g), "car close to the world's motion");
  check(VehicleVectorUsable(-200, 90, -200, 0, g), "car crossing");
  // Parked, camera still.
  check(VehicleVectorUsable(0, 0, 0, 0, g), "all still");
  // Garbage of a placed car: far from both.
  check(!VehicleVectorUsable(900, 0, 0, 0, g), "teleported, camera still");
  check(!VehicleVectorUsable(0, -900, 300, 0, g), "teleported, camera moving");
  check(!VehicleVectorUsable(121, 0, -121, 0, g), "just outside both");
  // Each axis counts.
  check(!VehicleVectorUsable(0, 130, 400, 0, g), "one axis long");
  check(!VehicleVectorUsable(130, 0, 0, 400, g), "other axis long");
  // Not numbers.
  check(!VehicleVectorUsable(nan, 0, 0, 0, g), "nan x");
  check(!VehicleVectorUsable(0, nan, 0, 0, g), "nan y");
  check(!VehicleVectorUsable(inf, 0, 0, 0, g), "inf");
  // Frame generation's depth: near 0.2 m, so 4 m away is 0.05.
  const float near_plane = 0.2f;
  const auto fg = [&](float depth, bool vehicle, float mx, float my) {
    return FrameGenerationDepth(depth, vehicle, mx, my, g, near_plane);
  };
  check(fg(0.05f, true, 0, 0) == 0.2f, "the chase car says nearer");
  check(fg(0.05f, true, 5, -8) == 0.2f, "a little shake");
  check(fg(0.05f, false, 0, 0) == 0.05f, "not the player's car");
  check(fg(0.05f, true, 200, 0) == 0.05f, "a car that moves across");
  check(fg(0.05f, true, 0, -200) == 0.05f, "a car that moves down");
  check(fg(0.4f, true, 0, 0) == 0.4f, "the cabin, half a metre");
  check(fg(0.01f, true, 0, 0) == 0.01f, "20 m away");
  check(fg(0.0f, false, 0, 0) == 0.0f, "sky");
  check(fg(0.099f, true, 0, 0) < 1.0f, "stays under the near plane");
  check(fg(0.05f, true, nan, 0) == 0.05f, "nan vector");
  // Which car: the player's body is ID 3, a wheel proxy 7.
  constexpr unsigned int own = (1u << 3) | (1u << 7);
  const auto at = [&](unsigned int id, unsigned int ids) { return fg(0.05f, IsOwnCar(id, ids), 0, 0); };
  check(at(3, own) == 0.2f, "own car");
  check(at(7, own) == 0.2f, "own wheel proxy");
  check(at(4, own) == 0.05f, "another car at the same depth");
  check(at(0, own | 1u) == 0.05f, "the world");
  check(at(3, 0u) == 0.05f, "no own car");
  check(at(35, own) == 0.05f, "an ID past the mask");
  std::printf("%d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
