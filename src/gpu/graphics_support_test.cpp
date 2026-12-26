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

  for (Answer d3d12 : kAll) {
    int vulkan_asked = 0;
    const Facts facts = mcla::gpu::support::Ask(
        [d3d12](std::string& card) {
          card = d3d12 == Answer::kUnknown ? "" : "first";
          return d3d12;
        },
        [&vulkan_asked](std::string& card) {
          ++vulkan_asked;
          card = "second";
          return Answer::kNo;
        });
    Check(vulkan_asked == (d3d12 == Answer::kYes ? 0 : 1), "Vulkan is asked only when Direct3D 12 did not say yes");
    Check(facts.d3d12 == d3d12, "Direct3D 12's answer is kept");
    Check(facts.card == (d3d12 == Answer::kUnknown ? "second" : "first"), "the first card with a name is named");
  }
  std::printf(g_failed ? "%d failed\n" : "passed\n", g_failed);
  return g_failed ? 1 : 0;
}
