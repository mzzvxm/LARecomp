#include "puddle_transform.h"

#include <cstdio>
#include <string>

int main() {
  int checks = 0, failed = 0;
  const auto check = [&](bool ok, const char* label) { ++checks; if (!ok) { ++failed; std::printf("FAIL %s\n", label); } };
  const std::string declarations =
      "#define Input_Texture2DDescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 12)\n"
      "#define g_InvResolutionScale      vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 592)\n"
      "float2 g_InvResolutionScale : packoffset(c37.x);\nvoid main() {\n";
  std::string road = declarations + "\tr1.x = tfetch2D(Input_Texture2DDescriptorIndex, s, uv, 0).z;\n"
      "\tr2.x = saturate(r1.x * gReflectionParams.x + bias);\n"
      "\tr3 = tfetch2D(ReflectionSampler_Texture2DDescriptorIndex, s, uv, 0);\n}\n";
  check(larecomp::shaderpack::TransformPuddleMask(road), "road reflection weight is transformed");
  check(road.find("r1.x = PuddleMaskValue(r1.x, g_PuddleMask, gReflectionParams.x)") != std::string::npos, "the sampled mask is adjusted");
  std::string water = declarations + "\tr1.xyzw = tfetch2D(Input_Texture2DDescriptorIndex, s, uv, 0).xyzw;\n"
      "\tnormal = r1.xy;\n\tr3 = tfetch2D(ReflectionSampler_Texture2DDescriptorIndex, s, uv, 0);\n}\n";
  const std::string original = water;
  check(!larecomp::shaderpack::TransformPuddleMask(water) && water == original, "water normal input stays unchanged");
  std::string no_weight = declarations + "\tr1.x = tfetch2D(Input_Texture2DDescriptorIndex, s, uv, 0).z;\n"
      "\tr3 = tfetch2D(ReflectionSampler_Texture2DDescriptorIndex, s, uv, 0);\n}\n";
  check(!larecomp::shaderpack::TransformPuddleMask(no_weight), "a sample without weather-weighted reflection is unchanged");
  std::string overwritten = declarations + "\tr1.x = tfetch2D(Input_Texture2DDescriptorIndex, s, uv, 0).z;\n"
      "\tr1.xy = other;\n\tr2.x = r1.x * gReflectionParams.x;\n"
      "\tr3 = tfetch2D(ReflectionSampler_Texture2DDescriptorIndex, s, uv, 0);\n}\n";
  check(!larecomp::shaderpack::TransformPuddleMask(overwritten), "overwritten data is not mistaken for the sampled mask");
  std::printf("Puddle transform: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
