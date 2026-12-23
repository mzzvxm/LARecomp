#pragma once
// How much of the sun's glare the volumetric clouds let through. The game sizes its glare by an
// occlusion query of the sun's quad against depth, and clouds write no depth, so the count the
// game is given is scaled by the clouds' transmittance toward the sun, read from the cloud
// panorama (hlsl/clouds_pano_cs.hlsl: alpha is the light that comes through).

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mcla::gpu::clouds {

// Side of the square of panorama texels averaged around the sun.
inline constexpr uint32_t kSunBox = 4;

struct SunBox {
  uint32_t x = 0;
  uint32_t y = 0;
};

// Top left texel of the kSunBox square around the unit direction (Y up). The panorama's mapping:
// u = azimuth atan2(x, -z) over the full turn, v with y = (1 - v)^2.
inline SunBox SunPanoBox(const float dir[3], uint32_t width, uint32_t height) {
  const float u = std::atan2(dir[0], -dir[2]) / 6.28318530718f + 0.5f;
  const float v = 1.0f - std::sqrt(std::clamp(dir[1], 0.0f, 1.0f));
  auto origin = [](float at, uint32_t size) {
    const float first = std::round(at * float(size)) - float(kSunBox / 2);
    return uint32_t(std::clamp(first, 0.0f, float(size - kSunBox)));
  };
  return {origin(u, width), origin(v, height)};
}

inline float HalfToFloat(uint16_t h) {
  const int exponent = (h >> 10) & 0x1F;
  const int mantissa = h & 0x3FF;
  const float sign = (h & 0x8000) ? -1.0f : 1.0f;
  if (exponent == 0) return sign * std::ldexp(float(mantissa), -24);
  if (exponent == 31) return mantissa ? 1.0f : sign * 65504.0f;
  return sign * std::ldexp(float(mantissa | 0x400), exponent - 25);
}

// Mean alpha of a box of RGBA16F texels whose rows are `row_texels` apart.
inline float BoxTransmittance(const uint16_t* texels, uint32_t row_texels) {
  float sum = 0.0f;
  for (uint32_t y = 0; y < kSunBox; ++y) {
    for (uint32_t x = 0; x < kSunBox; ++x) {
      sum += std::clamp(HalfToFloat(texels[(y * row_texels + x) * 4 + 3]), 0.0f, 1.0f);
    }
  }
  return sum / float(kSunBox * kSunBox);
}

// The share of the glare's samples to deliver. Strength 0 leaves the glare as the game draws it.
inline float GlareVisibility(float transmittance, float strength) {
  return std::clamp(1.0f + (transmittance - 1.0f) * std::clamp(strength, 0.0f, 1.0f), 0.0f, 1.0f);
}

// Whether the clouds were recorded in this frame or the two before it (frames count from 1,
// 0: never). The garage, the menus and clouds switched off record none, and what was read
// toward the sun before that says nothing about them.
inline bool RecordedRecently(uint64_t frame, uint64_t recorded_frame) {
  return recorded_frame != 0 && frame - recorded_frame <= 2;
}

// The share of the sun query's samples to deliver now.
inline float SunQueryVisibility(bool clouds_on, bool panorama_ready, uint64_t frame,
                                uint64_t recorded_frame, float transmittance, float strength) {
  if (!clouds_on || !panorama_ready || !RecordedRecently(frame, recorded_frame)) return 1.0f;
  return GlareVisibility(transmittance, strength);
}

// The count the game is given for an occlusion query that saw `samples`.
inline uint32_t DeliveredSamples(double samples, float visibility) {
  const double rounded = std::round(samples * double(visibility));
  return rounded >= double(UINT32_MAX) ? UINT32_MAX : uint32_t(rounded);
}

}  // namespace mcla::gpu::clouds
