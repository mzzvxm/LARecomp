#pragma once

#include <algorithm>
#include <string>
#include <string_view>

namespace larecomp::shaderpack {

inline constexpr std::string_view kPuddleMaskHlsl =
    "float PuddleMaskValue(float value, float selected, float wet) { return lerp(value, value * 0.22f, saturate(selected * wet)); }\n";

// Only a scalar slot-3 sample used as a weather-scaled reflection weight is
// a puddle mask. A height/specular sample used to perturb a normal is not.
inline bool TransformPuddleMask(std::string& hlsl) {
  constexpr std::string_view offset = "_Texture2DDescriptorIndex vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 12)";
  const size_t declaration = hlsl.find(offset);
  if (declaration == std::string::npos) return false;
  const size_t name_start = hlsl.rfind("#define ", declaration);
  if (name_start == std::string::npos) return false;
  const std::string name = hlsl.substr(name_start + 8, declaration - (name_start + 8));
  const std::string fetch = "tfetch2D(" + name + "_Texture2DDescriptorIndex,";
  const size_t call = hlsl.find(fetch, hlsl.find("void main("));
  if (call == std::string::npos || hlsl.find(fetch, call + 1) != std::string::npos) return false;
  const size_t line = hlsl.rfind('\n', call);
  const size_t eq = hlsl.find(" = ", line);
  const size_t end = hlsl.find(';', call);
  if (line == std::string::npos || eq == std::string::npos || eq >= call || end == std::string::npos ||
      end < call + 3 || hlsl.substr(end - 2, 2) != ".z") return false;
  std::string dest = hlsl.substr(line + 1, eq - line - 1);
  const size_t first = dest.find_first_not_of(" \t");
  if (first == std::string::npos) return false;
  dest.erase(0, first);
  const size_t dot = dest.find('.');
  if (dest.empty() || dest[0] != 'r' || dot == std::string::npos || dot + 2 != dest.size()) return false;
  const std::string tail = hlsl.substr(end + 1);
  const size_t use = std::min(tail.find(dest + " * gReflectionParams.x"), tail.find("gReflectionParams.x * " + dest));
  if (use == std::string::npos || tail.find("tfetch2D(ReflectionSampler_") == std::string::npos) return false;
  const std::string prefix = dest.substr(0, dot + 1);
  for (size_t at = 0; at < use;) {
    const size_t next = tail.find('\n', at);
    const size_t endline = next == std::string::npos ? tail.size() : next;
    const size_t start = tail.find_first_not_of(" \t\r\n", at);
    if (start != std::string::npos && start < endline && tail.compare(start, prefix.size(), prefix) == 0) {
      const size_t space = tail.find(' ', start + prefix.size());
      if (space < endline && tail.compare(space, 3, " = ") == 0 &&
          tail.substr(start + prefix.size(), space - start - prefix.size()).find(dest.back()) != std::string::npos) return false;
    }
    if (next == std::string::npos) break;
    at = next + 1;
  }

  constexpr std::string_view spirv = "#define g_InvResolutionScale      vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 592)";
  constexpr std::string_view dxil = "float2 g_InvResolutionScale : packoffset(c37.x);";
  const size_t a = hlsl.find(spirv), b = hlsl.find(dxil);
  if (a == std::string::npos || b == std::string::npos || a >= b || b >= call) return false;
  hlsl.insert(end + 1, "\n\t" + dest + " = PuddleMaskValue(" + dest + ", g_PuddleMask, gReflectionParams.x); ");
  hlsl.insert(b + dxil.size(), " \\\n    float g_PuddleMask : packoffset(c37.z);");
  hlsl.insert(a + spirv.size(), "\n#define g_PuddleMask vk::RawBufferLoad<float>(g_PushConstants.SharedConstants + 600)");
  hlsl.insert(0, kPuddleMaskHlsl);
  return true;
}

}  // namespace larecomp::shaderpack
