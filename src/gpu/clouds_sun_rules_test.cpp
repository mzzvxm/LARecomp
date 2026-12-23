// The sun's glare behind clouds (clouds_sun_rules.h): where the sun is in the cloud panorama,
// what the box around it reads, and what share of the glare is left.
//
// Build the CMake target larecomp_clouds_sun_rules_test and run it, with the src/gpu folder if
// the sources are not where they were compiled (exit 0 = passed).

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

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

bool Holds(const std::filesystem::path& file, const char* call) {
  std::ifstream in(file, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  return text.str().find(call) != std::string::npos;
}
}  // namespace

int main(int argc, char** argv) {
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

  Check(SunQueryVisibility(true, true, 100, 100, 0.25f, 1.0f) == 0.25f, "this frame's clouds dim");
  Check(SunQueryVisibility(true, true, 101, 100, 0.25f, 1.0f) == 0.25f, "a frame old still does");
  Check(SunQueryVisibility(true, true, 103, 100, 0.25f, 1.0f) == 1.0f,
        "a view that records no clouds keeps the game's count");
  Check(SunQueryVisibility(true, true, 100, 0, 0.25f, 1.0f) == 1.0f, "none recorded yet");
  Check(SunQueryVisibility(false, true, 100, 100, 0.25f, 1.0f) == 1.0f, "clouds switched off");
  Check(SunQueryVisibility(true, false, 100, 100, 0.25f, 1.0f) == 1.0f, "no panorama");
  Check(DeliveredSamples(1250.0, 1.0f) == 1250, "a clear sky delivers the count as it is");
  Check(DeliveredSamples(1250.0, 0.25f) == 313, "a thin cloud delivers a quarter of it");
  Check(DeliveredSamples(1250.0, 0.0f) == 0, "a thick cloud delivers none of it");
  Check(DeliveredSamples(1e12, 1.0f) == UINT32_MAX, "a count past 32 bits stays at the top");

  // The calls only the game can run: the text of the renderer's sources has to hold them.
  const std::filesystem::path gpu =
      argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path(__FILE__).parent_path();
  Check(Holds(gpu / "occlusion.cpp", "clouds::DeliveredSamples(use.samples, sun_visibility_)"),
        "the delivered count is scaled");
  Check(Holds(gpu / "clouds.cpp", "clouds::SunQueryVisibility("), "the clouds answer with that rule");
  Check(Holds(gpu / "renderer.cpp", "occlusion_.SetSunVisibility(clouds_.SunGlareVisibility())"),
        "the renderer tells the queries what the clouds let through");

  std::printf(failures ? "%d failures\n" : "passed\n", failures);
  return failures ? 1 : 0;
}
