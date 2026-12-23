// Exercise the real CarFrame accessor with a tracker whose previous ID is stale.
#include "car_frame.h"

#include <cstdio>

namespace mcla::gpu {
// This test needs no model walk or geometry reader; the frame and its real
// identity tracker are otherwise constructed normally.
class car_model_walk::Walker::Source {};
car_model_walk::Walker::Walker() = default;
car_model_walk::Walker::~Walker() = default;
CarFrame::~CarFrame() = default;
bool CarFrame::Reader::ReadTriangles(std::vector<float>*, std::vector<uint32_t>*, std::vector<float>*) const { return false; }
bool CarFrame::Reader::ReadTexcoords(std::vector<float>*) const { return false; }

struct CarFrameIdentityTest {
  static bool Check() {
    CarFrame frame;
    frame.tracker_.BeginFrame(3);
    if (frame.PlayerDepthId() != 0) return false;
    const double player[3] = {0.0, 0.0, 0.0};
    frame.tracker_.OnDraw(3, player, player);
    if (frame.PlayerDepthId() != 3) return false;
    frame.tracker_.BeginFrame(3);
    return frame.PlayerDepthId() == 0;
  }
};
}  // namespace mcla::gpu

// A body draw whose depth range a large guest offset moved: the car's effects draw with the range before the move, the draw's own stays.
static bool WorldViewportIsUnshifted() {
  mcla::gpu::car_frame::Draw draw;
  draw.viewport.viewport = plume::RenderViewport(2.0f, 3.0f, 1280.0f, 720.0f, 0.038f, 1.0f);
  draw.world_min_depth = 0.0f;
  const plume::RenderViewport world = mcla::gpu::car_frame::WorldViewport(draw);
  return world.minDepth == 0.0f && world.maxDepth == 1.0f && world.x == 2.0f && world.y == 3.0f && world.width == 1280.0f &&
         world.height == 720.0f && draw.viewport.viewport.minDepth == 0.038f;
}

int main() {
  if (!WorldViewportIsUnshifted()) {
    std::fprintf(stderr, "FAIL: the car effects' viewport keeps a moved depth range\n");
    return 1;
  }
  if (!mcla::gpu::CarFrameIdentityTest::Check()) {
    std::fprintf(stderr, "FAIL: player depth uses a previous frame's ID or loses a confirmed ID\n");
    return 1;
  }
  std::puts("PASS: CarFrame player depth uses only this frame's confirmed ID");
  return 0;
}
