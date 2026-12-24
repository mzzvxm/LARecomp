// Unit tests for shaderpack variant "car_paint" (feature 20: vehicle paint + glass, CPU-inverted gWorld).
// Usage: larecomp_car_paint_test [<cars_hlsl_dir> [<gbuffer_common_hlsli> [<out_dir>]]]

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "shaderpack/pack_format.h"
#include "shaderpack/variant_chain.h"
#include "shaderpack/variants/car_paint.h"
#include "shaderpack/variants/car_selfrefl.h"
#include "shaderpack/variants/gbuffer_cars.h"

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

  const uint32_t selfrefl = chain::FeatureBit(sp::kFeatureCarSelfRefl);
  const uint32_t gbuf = chain::FeatureBit(sp::kFeatureGBuffer);
  const uint32_t paint = chain::FeatureBit(sp::kFeatureCarPaint);

  Check(chain::CanCompose(selfrefl | paint), "car_selfrefl + car_paint compose");
  Check(chain::CanCompose(gbuf | paint), "gbuffer + car_paint compose");
  Check(chain::CanCompose(selfrefl | gbuf | paint), "car_selfrefl + gbuffer + car_paint compose");

  Check(chain::OffsetOf(paint, sp::kFeatureCarPaint) == 608, "solo car_paint offset is 608");
  Check(chain::OffsetOf(selfrefl | paint, sp::kFeatureCarPaint) == 608 + 112, "car_selfrefl+car_paint offset is 720");
  Check(chain::OffsetOf(selfrefl | gbuf | paint, sp::kFeatureCarPaint) == 608 + 112 + 48,
        "car_selfrefl+gbuffer+car_paint offset is 768");
  Check(chain::LayoutConstants(paint).total_bytes == 608 + 176, "solo car_paint total bytes is 784");
}

void TestOnRetailShaders(const fs::path& cars_dir, const fs::path& gbuffer_hlsli, const fs::path& out_dir) {
  const std::string gb_helper = gbuffer_hlsli.empty() ? std::string() : ReadFile(gbuffer_hlsli);
  const auto emit = [&](const std::string& filename, const std::string& text) {
    if (!out_dir.empty()) WriteFile(out_dir / filename, text);
  };

  struct PsCase {
    const char* file;
    const char* name;
    const char* tag;
    uint64_t key;
    bool has_selfrefl;
    bool has_gbuffer_normal;
  };
  const PsCase kPsCases[] = {
      {"xCarPaintCustomizable__PS_CarPaint.hlsl", "xCarPaintCustomizable__PS_CarPaint", "PS_CarPaint", sp::kCarPaint.key, true, true},
      {"xAmbientCarPaint__PSAmbientCarPaint.hlsl", "xAmbientCarPaint__PSAmbientCarPaint", "PSAmbientCarPaint", sp::kTrafficPaint.key, true, true},
      {"xCarGlass__PS_GlassFront.hlsl", "xCarGlass__PS_GlassFront", "PS_CarGlass", sp::kCarGlass.key, false, false},
      {"xCarGlass__PS_InteriorGlass.hlsl", "xCarGlass__PS_InteriorGlass", "PS_InteriorGlass", sp::kInteriorGlass.key, false, false},
      {"xAmbientCarGlass__PSAmbientGlassFront.hlsl", "xAmbientCarGlass__PSAmbientGlassFront", "PS_TrafficGlass", sp::kTrafficGlass.key, false, false},
      {"xBlackOpaqueGlass__PS_GlassFront.hlsl", "xBlackOpaqueGlass__PS_GlassFront", "PS_OpaqueGlass", sp::kOpaqueGlass.key, false, true},
      {"xCarPaintCustomizable__PS_HoodCarbonFiber.hlsl", "xCarPaintCustomizable__PS_HoodCarbonFiber", "PS_HoodCarbonFiber", 0, false, true},
      {"xCarbonFiber__PS_CarbonFiber.hlsl", "xCarbonFiber__PS_CarbonFiber", "PS_CarbonFiber", 0, false, true},
      {"xCarPaintNormalMapped__PS_CarPaintNormalMapped.hlsl", "xCarPaintNormalMapped__PS_CarPaintNormalMapped", "PS_CarPaintNormalMapped", 0, false, true},
      {"xCarPaint__PS_CarPaint.hlsl", "xCarPaint__PS_CarPaint", "PS_PlainCarPaint", 0, false, true},
      {"xCarPaint__PS_CarPaintLowLod.hlsl", "xCarPaint__PS_CarPaintLowLod", "PS_CarPaintLowLod", 0, false, true},
  };

  for (const auto& c : kPsCases) {
    const fs::path p = cars_dir / c.file;
    if (!fs::exists(p)) {
      Check(false, std::string("missing retail HLSL: ") + p.string());
      continue;
    }
    const std::string orig = EnsureCurrentSharedHeader(ReadFile(p));
    sp::VariantShader s;
    s.name = c.name;
    s.key = c.key;

    // 1. Solo car_paint
    {
      sp::StageContext ctx;
      ctx.constants_offset = 608;
      ctx.constants_bytes = 176;
      const auto r = sp::TransformCarPaintHlsl(s, orig, ctx);
      Check(r.ok, std::string(c.tag) + " solo: " + r.error);
      if (r.ok) emit(std::string(c.tag) + "_solo.hlsl", r.hlsl);
    }

    // 2. gbuffer + car_paint (all 5 shaders are in gbuffer_cars)
    if (!gb_helper.empty()) {
      sp::StageContext gb_ctx;
      gb_ctx.constants_offset = 608;
      gb_ctx.constants_bytes = 48;
      const auto r_gb = sp::TransformGBufferCarsHlsl(s, orig, gb_helper, gb_ctx, 3);
      Check(r_gb.ok, std::string(c.tag) + " gbuffer: " + r_gb.error);
      if (r_gb.ok) {
        sp::StageContext cp_ctx;
        cp_ctx.constants_offset = 608 + 48;
        cp_ctx.constants_bytes = 176;
        const auto r = sp::TransformCarPaintHlsl(s, r_gb.hlsl, cp_ctx);
        Check(r.ok, std::string(c.tag) + " gbuffer+car_paint: " + r.error);
        if (r.ok) {
          if (c.has_gbuffer_normal) {
            Check(r.hlsl.find("oC1 = GbRt1Encode(carPaintN);") != std::string::npos,
                  std::string(c.tag) + " forwards raindrop normal into G-buffer RT1");
          }
          emit(std::string(c.tag) + "_gb_paint.hlsl", r.hlsl);
        }
      }
    }

    // 3. car_selfrefl + gbuffer + car_paint (custom & traffic paint)
    if (c.has_selfrefl && !gb_helper.empty()) {
      sp::StageContext sr_ctx;
      sr_ctx.constants_offset = 608;
      sr_ctx.constants_bytes = 112;
      const auto r_sr = c.key == sp::kTrafficPaint.key ? sp::TransformCarSelfReflTrafficHlsl(s, orig, sr_ctx)
                                                       : sp::TransformCarSelfReflHlsl(s, orig, sr_ctx);
      Check(r_sr.ok, std::string(c.tag) + " car_selfrefl: " + r_sr.error);
      if (r_sr.ok) {
        sp::StageContext gb_ctx;
        gb_ctx.constants_offset = 608 + 112;
        gb_ctx.constants_bytes = 48;
        const auto r_gb = sp::TransformGBufferCarsHlsl(s, r_sr.hlsl, gb_helper, gb_ctx, 3);
        Check(r_gb.ok, std::string(c.tag) + " chain gbuffer: " + r_gb.error);
        if (r_gb.ok) {
          sp::StageContext cp_ctx;
          cp_ctx.constants_offset = 608 + 112 + 48;
          cp_ctx.constants_bytes = 176;
          const auto r = sp::TransformCarPaintHlsl(s, r_gb.hlsl, cp_ctx);
          Check(r.ok, std::string(c.tag) + " chain car_selfrefl+gbuffer+car_paint: " + r.error);
          if (r.ok) {
            Check(r.hlsl.find("oC1 = GbRt1Encode(carPaintN);") != std::string::npos,
                  std::string(c.tag) + " full chain forwards raindrop normal into G-buffer RT1");
            emit(std::string(c.tag) + "_sr_gb_paint.hlsl", r.hlsl);
          }
        }
      }
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  TestTable();
  if (argc >= 2) {
    fs::path cars_dir = argv[1];
    fs::path gbuffer_hlsli = argc >= 3 ? fs::path(argv[2]) : fs::path();
    fs::path out_dir = argc >= 4 ? fs::path(argv[3]) : fs::path();
    TestOnRetailShaders(cars_dir, gbuffer_hlsli, out_dir);
  }
  if (g_failures == 0) {
    std::printf("PASS: larecomp_car_paint_test\n");
    return 0;
  }
  std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
  return 1;
}
