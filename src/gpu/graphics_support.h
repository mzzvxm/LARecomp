#pragma once
// Whether this PC has any graphics card either renderer can use. The native renderer and the compatibility renderer both need
// Direct3D 12 or Vulkan; a PC with neither (an Intel HD 4000 on Windows, say) is told so in one box and the game closes.
// The words and the rule are here (standard library only, graphics_support_test.cpp); Probe() is in graphics_support.cpp.

#include <string>

namespace mcla::gpu::support {

// kUnknown: the question could not be asked. Only a plain kNo from both ends the game.
enum class Answer { kYes, kNo, kUnknown };

struct Facts {
  Answer d3d12 = Answer::kUnknown;  // a hardware adapter that makes a feature level 11_0 device (kNo off Windows)
  Answer vulkan = Answer::kUnknown;  // a hardware Vulkan device
  std::string card;                  // the graphics found, UTF-8; empty when none has a name
};

constexpr bool NothingCanRunTheGame(const Facts& facts) { return facts.d3d12 == Answer::kNo && facts.vulkan == Answer::kNo; }

inline std::string NoGraphicsText(const std::string& card) {
  std::string text =
      "Your graphics can't run LARecomp\n\nThe game needs a graphics card that supports Direct3D 12 or Vulkan.";
  if (!card.empty()) text += " This PC has: " + card + ".";
  return text;
}

// Asks Direct3D 12 and Vulkan. Creates nothing that stays. LARECOMP_TEST_NO_GRAPHICS=1 answers "neither", for testing the box.
Facts Probe();

}  // namespace mcla::gpu::support
