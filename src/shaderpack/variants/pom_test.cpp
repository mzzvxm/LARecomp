// Unit tests for shaderpack variant "pom" (feature 21: roads, sidewalks, ground, terrain POM).
// Usage: larecomp_pom_test [<city_hlsl_dir> [<out_dir>]]

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "shaderpack/pack_format.h"
#include "shaderpack/variant_chain.h"
#include "shaderpack/variants/pom.h"

namespace sp = larecomp::shaderpack;
namespace chain = sp::chain;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void Check(bool cond, const std::string& msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg.c_str());
    ++g_failures;
  }
}

std::string ReadFile(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string EnsureCurrentSharedHeader(std::string hlsl) {
  if (hlsl.find("g_InvResolutionScale") != std::string::npos) return hlsl;
  const std::string spirv_anchor =
      "#define g_BlendPremultConstant    vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + 544, 0x10)";
  if (const size_t pos = hlsl.find(spirv_anchor); pos != std::string::npos) {
    hlsl.insert(pos + spirv_anchor.size(),
                "\n#define g_InvResolutionScale      vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 592)");
  }
  const std::string dxil_anchor = "float4 g_BlendPremultConstant : packoffset(c34);";
  if (const size_t pos = hlsl.find(dxil_anchor); pos != std::string::npos) {
    hlsl.insert(pos + dxil_anchor.size(),
                " \\\n    float2 g_InvResolutionScale : packoffset(c37.x);");
  }
  return hlsl;
}

void WriteFile(const fs::path& p, const std::string& content) {
  fs::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

void TestTable() {
  const char* why = nullptr;
  Check(chain::TableIsValid(chain::kFeatures, &why), std::string("table valid: ") + (why ? why : ""));

  const uint32_t hl = chain::FeatureBit(sp::kFeatureHeadlight);
  const uint32_t gb = chain::FeatureBit(sp::kFeatureGBuffer);
  const uint32_t rm = chain::FeatureBit(sp::kFeatureRoadMirrorBlur);
  const uint32_t pom = chain::FeatureBit(sp::kFeaturePom);

  Check(chain::CanCompose(hl | pom), "headlight + pom compose");
  Check(chain::CanCompose(gb | pom), "gbuffer + pom compose");
  Check(chain::CanCompose(rm | pom), "road_mirror_blur + pom compose");
  Check(chain::CanCompose(hl | gb | rm | pom), "headlight + gbuffer + road_mirror_blur + pom compose");
  Check(chain::OffsetOf(pom, sp::kFeaturePom) == 608, "solo pom offset is 608");
  Check(chain::LayoutConstants(pom).total_bytes == 608 + 176, "solo pom total bytes is 784");
}

void TestOnRetailShaders(const fs::path& city_dir, const fs::path& out_dir) {
  static constexpr const char* kShaders[] = {
      "xCityRoad__PSCityRoad",
      "xCityRoad__PSMultiLight",
      "xCityTunnelRoad__PSCityTunnelRoad",
      "xCityTunnelRoad__PSMultiLight",
      "xCityRiverRoad__PSCityRiverRoad",
      "xCityRiverRoad__PSMultiLight",
      "xCitySidewalk__PSCitySidewalk",
      "xCitySidewalk__PSMultiLight",
      "xCityGroundGrime__PSCityGroundGrime",
      "xCityGroundGrime__PSMultiLight",
      "xCityGroundDecalGrime__PSCityGroundDecalGrime",
      "xCityGroundDecalGrime__PSMultiLight",
      "xCityGroundGrimeDecal__PSCityGroundGrimeDecal",
      "xCityGroundGrimeDecal__PSMultiLight",
      "xCityTerrain__PSCityTerrain",
      "xCityTerrain__PSMultiLight",
      "xCityGrass__PSCityGrass",
      "xCityGrass__PSMultiLight",
  };
  for (const char* name : kShaders) {
    const fs::path p = city_dir / (std::string(name) + ".hlsl");
    if (!fs::exists(p)) {
      Check(false, std::string("missing retail fixture ") + p.string());
      continue;
    }
    const std::string hlsl = EnsureCurrentSharedHeader(ReadFile(p));
    const sp::VariantTransformResult res = sp::TransformPomHlsl({name, 0}, hlsl, sp::SoloContext(sp::kFeaturePom));
    Check(res.ok && !res.skip, std::string(name) + " solo pom ok: " + res.error);
    if (res.ok && !out_dir.empty()) {
      WriteFile(out_dir / (std::string(name) + "_pom.hlsl"), res.hlsl);
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  TestTable();
  if (argc >= 2) {
    const fs::path out_dir = (argc >= 3) ? fs::path(argv[2]) : fs::path();
    TestOnRetailShaders(fs::path(argv[1]), out_dir);
  }
  if (g_failures != 0) {
    std::fprintf(stderr, "FAILED: %d check(s) failed\n", g_failures);
    return 1;
  }
  std::printf("PASS: larecomp_pom_test\n");
  return 0;
}
