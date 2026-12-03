#pragma once

#include <array>
#include <string_view>

#include "volumetrics_types.h"

namespace mcla::gpu::volumetrics {

inline constexpr std::array kStrengthWords = {"1", "2", "3", "4", "5"};
inline constexpr std::array kStrengthMultipliers = {0.25f, 0.5f, 1.0f, 1.5f, 2.0f};
inline constexpr std::size_t kDefaultStrengthIndex = 2;
inline constexpr auto kDefaultStrengthWord = kStrengthWords[kDefaultStrengthIndex];

constexpr std::size_t StrengthIndex(std::string_view word) {
  for (std::size_t i = 0; i < kStrengthWords.size(); ++i) {
    if (word == kStrengthWords[i]) return i;
  }
  return kDefaultStrengthIndex;
}

// At the gentlest level the added volume only lights the scene. Bring its
// original dimming back by level 3 and keep it there at the stronger levels.
constexpr float StrengthExtinction(float strength) {
  return strength < 1.0f ? (strength - kStrengthMultipliers.front()) / (1.0f - kStrengthMultipliers.front()) : 1.0f;
}

constexpr VolWorld ScaleStrength(VolWorld volume, float strength) {
  if (strength == 1.0f) return volume;
  for (int i = 0; i < 3; ++i) {
    volume.haze_colour[i] *= strength;
    volume.scale[i + 1] *= strength;
  }
  // Keep the soft cap's knee at the same point in the beam profile.
  volume.mix[1] *= strength;
  volume.scale[0] *= StrengthExtinction(strength);
  return volume;
}

}  // namespace mcla::gpu::volumetrics
