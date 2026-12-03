// Check the light beam level words and how each level changes the world constants.
// Build larecomp_volumetrics_strength_test and run it without the renderer.

#include "volumetrics_strength.h"

#include <bit>
#include <cstdio>

namespace vol = mcla::gpu::volumetrics;

namespace {

int checks = 0;
int failures = 0;

void Check(bool ok, const char* field, std::size_t level) {
  ++checks;
  if (!ok) {
    std::printf("FAIL level %zu: %s\n", level, field);
    ++failures;
  }
}

}  // namespace

int main() {
  constexpr std::array<std::string_view, 5> words = {"1", "2", "3", "4", "5"};
  constexpr std::array gains = {0.25f, 0.5f, 1.0f, 1.5f, 2.0f};
  constexpr std::array extinction = {0.0f, 1.0f / 3.0f, 1.0f, 1.0f, 1.0f};
  static_assert(vol::kStrengthWords.size() == words.size());

  constexpr vol::VolWorld original{
      .density = {0.01f, 8.0f, 15.0f, 2.0f},
      .noise = {0.5f, 0.02f, -0.0f, 16.0f},
      .sun_dir = {0.6f, 0.8f, 0.0f, 0.7f},
      .sun_colour = {0.7f, 0.5f, 0.1f, 0.6f},
      .haze_colour = {0.2f, 0.4f, 0.6f, 137.0f},
      .mix = {0.3f, 8.0f, 0.1f, 0.9f},
      .scale = {0.75f, 2.0f, 3.0f, 4.0f},
  };
  using Bits = std::array<uint32_t, sizeof(vol::VolWorld) / sizeof(uint32_t)>;

  for (std::size_t i = 0; i < words.size(); ++i) {
    const auto index = vol::StrengthIndex(words[i]);
    const auto gain = vol::kStrengthMultipliers[index];
    Check(vol::kStrengthWords[i] == words[i] && index == i, "setting word", i + 1);
    Check(gain == gains[i], "scattering gain", i + 1);
    Check(vol::StrengthExtinction(gain) == extinction[i], "extinction gain", i + 1);

    const auto scaled = vol::ScaleStrength(original, gain);
    Check(scaled.haze_colour[3] == original.haze_colour[3], "far distance", i + 1);
    Check(scaled.scale[1] == original.scale[1] * gains[i], "lamp strength", i + 1);
    auto expected = original;
    expected.haze_colour[0] *= gains[i];
    expected.haze_colour[1] *= gains[i];
    expected.haze_colour[2] *= gains[i];
    expected.mix[1] *= gains[i];
    expected.scale[0] *= extinction[i];
    expected.scale[1] *= gains[i];
    expected.scale[2] *= gains[i];
    expected.scale[3] *= gains[i];
    Check(std::bit_cast<Bits>(scaled) == std::bit_cast<Bits>(expected), "world constants", i + 1);
  }
  Check(std::bit_cast<Bits>(vol::ScaleStrength(original, vol::kStrengthMultipliers[vol::StrengthIndex("3")])) ==
            std::bit_cast<Bits>(original), "bit-identical level 3", 3);
  for (const std::string_view word : {"", "unknown", "0", "6", " 3"}) {
    Check(vol::StrengthIndex(word) == vol::StrengthIndex(vol::kDefaultStrengthWord), "unknown word uses the default",
          vol::kDefaultStrengthIndex + 1);
  }

  std::printf("volumetrics_strength_test: %d checks, %d failed\n", checks, failures);
  return failures != 0;
}
