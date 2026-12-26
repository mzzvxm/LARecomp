// A PC with neither Direct3D 12 nor Vulkan: when the game says so and what the box says. No device is made.

#include "graphics_support.h"

#include <cstdio>

namespace {
int g_failed = 0;
void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failed;
  }
}
}  // namespace

int main() {
  using mcla::gpu::support::Answer;
  using mcla::gpu::support::Facts;
  using mcla::gpu::support::NoGraphicsText;
  using mcla::gpu::support::NothingCanRunTheGame;

  constexpr Answer kAll[] = {Answer::kYes, Answer::kNo, Answer::kUnknown};
  for (Answer d3d12 : kAll) {
    for (Answer vulkan : kAll) {
      const bool wanted = d3d12 == Answer::kNo && vulkan == Answer::kNo;
      Check(NothingCanRunTheGame(Facts{d3d12, vulkan, {}}) == wanted, "only two plain noes end the game");
    }
  }
  Check(!NothingCanRunTheGame(Facts{}), "facts never asked for do not end the game");
  Check(NoGraphicsText("Intel(R) HD Graphics 4000") ==
            "Your graphics can't run LARecomp\n\nThe game needs a graphics card that supports Direct3D 12 or Vulkan. This PC "
            "has: Intel(R) HD Graphics 4000.",
        "the box names the graphics found");
  Check(NoGraphicsText("") ==
            "Your graphics can't run LARecomp\n\nThe game needs a graphics card that supports Direct3D 12 or Vulkan.",
        "with no name the sentence about this PC is left out");

  std::printf(g_failed ? "%d failed\n" : "passed\n", g_failed);
  return g_failed ? 1 : 0;
}
