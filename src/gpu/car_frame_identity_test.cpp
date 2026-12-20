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

int main() {
  if (!mcla::gpu::CarFrameIdentityTest::Check()) {
    std::fprintf(stderr, "FAIL: player depth uses a previous frame's ID or loses a confirmed ID\n");
    return 1;
  }
  std::puts("PASS: CarFrame player depth uses only this frame's confirmed ID");
  return 0;
}
