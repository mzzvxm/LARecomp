// The sun's glare behind clouds (clouds_sun_rules.h): where the sun is in the cloud panorama,
// what the box around it reads, and what share of the glare is left.
//
// Build the CMake target larecomp_clouds_sun_rules_test and run it (exit 0 = passed).

#include <cmath>
#include <cstdint>
#include <cstdio>

#include "clouds_sun_rules.h"

using namespace mcla::gpu::clouds;

namespace {
int failures = 0;
void Check(bool ok, const char* what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what);
  }
}

// The direction the panorama shader marches for a texel (clouds_pano_cs.hlsl).
void PanoRay(float x, float y, float out[3]) {
  const float u = (x + 0.5f) / 512.0f;
  const float v = (y + 0.5f) / 128.0f;
  const float az = (u - 0.5f) * 6.28318530718f;
  const float up = (1.0f - v) * (1.0f - v);
  const float side = std::sqrt(1.0f - up * up);
  out[0] = std::sin(az) * side;
  out[1] = up;
  out[2] = -std::cos(az) * side;
}
}  // namespace

int main() {
  // The box holds the texel whose ray is the sun's direction.
  for (float x = 2; x < 510; x += 29) {
    for (float y = 2; y < 126; y += 11) {
      float dir[3];
      PanoRay(x, y, dir);
      const SunBox box = SunPanoBox(dir, 512, 128);
      Check(x >= float(box.x) && x < float(box.x + kSunBox) && y >= float(box.y) &&
                y < float(box.y + kSunBox),
            "the box covers the sun's texel");
    }
  }
  const float zenith[3] = {0.0f, 1.0f, 0.0f};
  Check(SunPanoBox(zenith, 512, 128).y == 0, "a sun overhead reads the top rows");
  const float below[3] = {0.0f, -1.0f, 0.0f};
  Check(SunPanoBox(below, 512, 128).y == 128 - kSunBox, "a sun below the horizon stays inside");

  uint16_t texels[32 * kSunBox * 4] = {};
  auto fill = [&](uint16_t alpha) {
    for (uint32_t y = 0; y < kSunBox; ++y)
      for (uint32_t x = 0; x < kSunBox; ++x) texels[(y * 32 + x) * 4 + 3] = alpha;
  };
  fill(0x3C00);  // 1.0: clear sky
  Check(BoxTransmittance(texels, 32) == 1.0f, "a clear sky lets everything through");
  fill(0x3400);  // 0.25
  Check(BoxTransmittance(texels, 32) == 0.25f, "a thin cloud lets a quarter through");
  fill(0x0000);
  Check(BoxTransmittance(texels, 32) == 0.0f, "a thick cloud lets nothing through");

  Check(GlareVisibility(1.0f, 1.0f) == 1.0f, "clear sky keeps the whole glare");
  Check(GlareVisibility(0.0f, 1.0f) == 0.0f, "a thick cloud hides the glare");
  Check(GlareVisibility(0.25f, 1.0f) == 0.25f, "a thin cloud dims it");
  Check(GlareVisibility(0.0f, 0.0f) == 1.0f, "strength 0 leaves the game's glare");

  std::printf(failures ? "%d failures\n" : "passed\n", failures);
  return failures ? 1 : 0;
}
