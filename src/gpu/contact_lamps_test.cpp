// Check of the lamps the contact shadows know about (contact_lamps.h) and of the share of the sun they leave
// (hlsl/contact_lamps.hlsli, compiled here as C++). The right answer: a surface lit by the ambient, a sun that is blocked and a
// lamp ends up lit by the ambient and the lamp, channel by channel, so never darker nor of another hue than without the sun.
// A program of its own: no renderer, no GPU. Given the src/gpu folder it also checks the apply's wiring. Exit 0 = passed.
//
//   cmake --build <build dir> --target larecomp_contact_lamps_test
//   <build dir>/src/gpu/larecomp_contact_lamps_test <src/gpu dir>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "contact_lamps.h"

#define CONTACT_LAMPS_SHARE_ONLY
#include "hlsl/contact_lamps.hlsli"

namespace {

namespace cl = mcla::gpu::contact_lamps;
using larecomp::gpu::GpuLight;
using larecomp::gpu::Light;
using larecomp::gpu::LightLaw;

int g_checks = 0, g_failed = 0;
void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

void CheckShare() {
  const float albedo = 0.3f;
  // A warm low sun, a cool sky, white and warm lamps: red, green, blue.
  const float ambient[3] = {0.10f, 0.13f, 0.18f}, sun[3] = {0.60f, 0.35f, 0.15f};
  for (const float strength : {0.0f, 0.4f, 1.0f, 4.0f}) {
    const float lamp[3] = {1.0f * strength, 0.9f * strength, 0.7f * strength};
    for (int c = 0; c < 3; ++c) {
      const float lit = albedo * (ambient[c] + sun[c] + lamp[c]);
      const float shadowed = lit * (1.0f - ContactSunShare(ambient[c], sun[c], lamp[c]));
      Check(std::fabs(shadowed - albedo * (ambient[c] + lamp[c])) < 1e-6f, "a blocked sun leaves the ambient and the lamps, each channel");
    }
  }
  Check(ContactSunShare(0.1f, 0.3f, 0.0f) == 0.3f / (0.1f + 0.3f + 0.0f), "no lamp: the share as it was");
  Check(ContactSunShare(0.0f, 0.0f, 0.0f) == 0.0f, "no light: no share");
}

Light Make(LightLaw law, float x, float z, float colour, float range) {
  Light l;
  l.law = law;
  l.pos[0] = x;
  l.pos[2] = z;
  l.color[0] = l.color[1] = l.color[2] = colour;
  l.range = range;
  return l;
}

void CheckPick() {
  const float anchor[3] = {0.0f, 0.0f, 0.0f};
  Check(cl::Score(Make(LightLaw::kGameLamp, 500, 0, 55, 74), anchor) == 0.0f, "a lamp out of reach is not listed");
  Check(cl::Score(Make(LightLaw::kGameLamp, 5, 0, 0, 74), anchor) == 0.0f, "a dark lamp is not listed");
  Check(cl::Score(Make(LightLaw::kHeadlight, 40, 0, 0.5f, 40), anchor) > cl::Score(Make(LightLaw::kGameLamp, 1, 0, 100, 74), anchor), "the cars' beams come first");
  cl::Set set;
  for (int i = 0; i < 40; ++i) {
    const Light l = Make(LightLaw::kGameLamp, float(i), 0, 55, 74);
    set.Add(larecomp::gpu::PackGpuLight(l), cl::Score(l, anchor));
  }
  Check(set.count == cl::kMaxLamps, "no more than the image holds");
  bool near = true;
  for (uint32_t i = 0; i < set.count; ++i) near = near && set.entries[i].light.row0[0] < 24.0f;
  Check(near, "the best are kept");
}

void CheckRows() {
  Light l = Make(LightLaw::kHeadlight, 100.0f, -20.0f, 2.0f, 35.0f);
  l.law_a = 26.0f;
  l.flags = 3u << 4;  // the shoulder
  const float camera[3] = {90.0f, 1.0f, -10.0f};
  cl::Row first, second;
  cl::LampRows(larecomp::gpu::PackGpuLight(l), camera, &first, &second);
  Check(first[0] == 10.0f && first[1] == -1.0f && first[2] == -10.0f && first[3] == 35.0f, "the position is from the camera, then the range");
  Check(first[8] == 2.0f, "the colour");
  Check(second[0] == float(uint32_t(LightLaw::kHeadlight)) && second[1] == 26.0f && second[2] == 3.0f, "the law, its number and the shoulder");
}

void CheckSources(const std::string& dir) {
  const auto read = [&](const char* name) {
    std::ifstream file(dir + "/" + name, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  };
  const std::string shader = read("hlsl/ao_apply_ps.hlsl"), lamps = read("hlsl/contact_lamps.hlsli"), cpp = read("ao.cpp");
  const auto has = [](const std::string& text, const char* what) { return text.find(what) != std::string::npos; };
  Check(has(shader, "if (LampsOn() && cs < 0.999f && contact_fade > 0.0f) {"), "the lamps cost a pixel only where a lamp is lit and a shadow takes something");
  Check(has(shader, "(asuint(g_push.shape.w) & 0x80000000u) != 0u") && cl::kApplyLampsBit == 0x80000000u, "the lamps' bit");
  Check(has(lamps, "i < 12;") && cl::kMaxLamps == 12, "the shader reads as many lamps as are written");
  Check(has(lamps, "const int row = 2 + 2 * i;") && cl::kFirstLampRow == 2 && cl::kBasisRow == 1, "the rows");
  Check(has(lamps, "BindlessTexture2DIndex(image)"), "the image's index is guarded");
  Check(has(cpp, "(lamps.count != 0 ? contact_lamps::kApplyLampsBit : 0u)"), "the bit is set only with lamps");
  Check(!has(cpp, "kWantedByContact"), "street lamps are not counted");
}

}  // namespace

int main(int argc, char** argv) {
  CheckShare();
  CheckPick();
  CheckRows();
  if (argc > 1) CheckSources(argv[1]);
  std::printf("contact_lamps_test: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
