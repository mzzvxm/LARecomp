#include "fg_xess_frame_rules.h"

#include <cstdio>

int main() {
  using namespace mcla::gpu;
  int failures = 0;
  const auto check = [&](bool pass, const char* name) {
    if (!pass) {
      std::fprintf(stderr, "FAIL %s\n", name);
      ++failures;
    }
  };
  constexpr XessExtent render{1280, 720}, smaller{960, 540};
  check(XessMotionMatches(9, 9, render, render, render), "current render-sized inputs");
  check(!XessMotionMatches(9, 8, render, render, render), "reject the previous frame's inputs");
  check(!XessMotionMatches(9, 9, render, smaller, render), "reject smaller depth");
  check(!XessMotionMatches(9, 9, render, render, smaller), "reject smaller motion");
  check(!XessMotionMatches(9, 9, {}, {}, {}), "reject zero areas");
  check(!XessMotionMatches(9, 9, {0, 720}, {0, 720}, {0, 720}), "reject zero width");
  check(!XessMotionMatches(9, 9, {1280, 0}, {1280, 0}, {1280, 0}), "reject zero height");

  constexpr XessGeometry fitted{render, {1920, 1080}, {320, 180, 1280, 720}};
  constexpr XessInputHistory previous{9, fitted};
  check(!previous.ResetFor(10, fitted, false), "history continues with the next matching frame");
  check(previous.ResetFor(10, fitted, true), "reset on camera cut");
  check(previous.ResetFor(11, fitted, false), "reset after a missed frame");
  check(XessInputHistory{}.ResetFor(10, fitted, false), "reset after a skipped present");
  check(XessInputHistory{0, fitted}.ResetFor(1, fitted, false), "a missing previous frame always resets");
  check(previous.ResetFor(10, {render, {1920, 1080}, {321, 180, 1280, 720}}, false), "reset after region moves");
  check(previous.ResetFor(10, {smaller, fitted.output, fitted.region}, false), "reset after render size changes");
  check(previous.ResetFor(10, {render, {1600, 900}, fitted.region}, false), "reset after output size changes");

  const temporal::Mat4 matrix{{{1.0, 2.5, 3.0, 4.0}, {5.0, 6.0, 7.0, 8.0},
                               {9.0, 10.0, 11.0, 12.0}, {13.0, 14.0, 15.0, 16.0}}};
  check(XessRowMajor(matrix) == std::array{1.f, 2.5f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f,
                                           9.f, 10.f, 11.f, 12.f, 13.f, 14.f, 15.f, 16.f},
        "camera constants retain row-major order");
  std::printf("XeSS frame inputs: %d failure(s)\n", failures);
  return failures != 0;
}
