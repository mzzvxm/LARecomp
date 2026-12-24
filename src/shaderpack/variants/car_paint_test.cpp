// Unit tests for shaderpack variants "car_paint" (feature 20) and "car_rain_vs" (feature 21).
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

// Offline translated HLSL snapshots in LARecomp_Shaderwork may predate g_InvResolutionScale;
// inject the current translator's header lines so DeclareConstants matches the live pack format.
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
  const uint32_t gbuf_vs = chain::FeatureBit(sp::kFeatureGBufferVs);
  const uint32_t rain_vs = chain::FeatureBit(sp::kFeatureCarRainVs);

  Check(chain::CanCompose(selfrefl | paint), "car_selfrefl + car_paint compose");
  Check(chain::CanCompose(gbuf | paint), "gbuffer + car_paint compose");
  Check(chain::CanCompose(selfrefl | gbuf | paint), "car_selfrefl + gbuffer + car_paint compose");
  Check(chain::CanCompose(gbuf_vs | rain_vs), "gbuffer_vs + car_rain_vs compose");

  Check(chain::OffsetOf(paint, sp::kFeatureCarPaint) == 608, "solo car_paint offset is 608");
  Check(chain::OffsetOf(selfrefl | paint, sp::kFeatureCarPaint) == 608 + 112, "car_selfrefl+car_paint offset is 720");
  Check(chain::OffsetOf(selfrefl | gbuf | paint, sp::kFeatureCarPaint) == 608 + 112 + 48,
        "car_selfrefl+gbuffer+car_paint offset is 768");
}

void TestOnRetailShaders(const fs::path& cars_dir, const fs::path& gbuffer_hlsli, const fs::path& out_dir) {
  const std::string gb_helper = gbuffer_hlsli.empty() ? std::string() : ReadFile(gbuffer_hlsli);
  const auto emit = [&](const std::string& filename, const std::string& text) {
    if (!out_dir.empty()) WriteFile(out_dir / filename, text);
  };

  // 1. Custom VS_CarPaint
  {
    const fs::path p = cars_dir / "xCarPaintCustomizable__VS_CarPaint.hlsl";
    if (fs::exists(p)) {
      sp::VariantShader s;
      s.name = "xCarPaintCustomizable__VS_CarPaint";
      sp::StageContext ctx;
      ctx.constants_bytes = 0;
      const auto r = sp::TransformCarRainVsHlsl(s, ReadFile(p), ctx);
      Check(r.ok, "VS_CarPaint car_rain_vs: " + r.error);
      if (r.ok) emit("VS_CarPaint_rain.hlsl", r.hlsl);
    }
  }

  // 2. Traffic VSAmbientCarPaint (solo + composed with gbuffer_vs)
  {
    const fs::path p = cars_dir / "xAmbientCarPaint__VSAmbientCarPaint.hlsl";
    if (fs::exists(p)) {
      sp::VariantShader s;
      s.name = "xAmbientCarPaint__VSAmbientCarPaint";
      sp::StageContext ctx;
      ctx.constants_bytes = 0;
      const std::string orig = ReadFile(p);

      const auto r_solo = sp::TransformCarRainVsHlsl(s, orig, ctx);
      Check(r_solo.ok, "VSAmbientCarPaint car_rain_vs solo: " + r_solo.error);
      if (r_solo.ok) emit("VSAmbientCarPaint_rain.hlsl", r_solo.hlsl);

      const auto r_gb = sp::TransformGBufferCarsVsHlsl(s, orig, ctx);
      Check(r_gb.ok, "VSAmbientCarPaint gbuffer_vs: " + r_gb.error);
      if (r_gb.ok) {
        const auto r_comp = sp::TransformCarRainVsHlsl(s, r_gb.hlsl, ctx);
        Check(r_comp.ok, "VSAmbientCarPaint gbuffer_vs + car_rain_vs: " + r_comp.error);
        if (r_comp.ok) emit("VSAmbientCarPaint_gb_rain.hlsl", r_comp.hlsl);
      }
    }
  }

  // 3. Custom PS_CarPaint & Traffic PSAmbientCarPaint across all 4 compositions
  struct PsCase {
    const char* file;
    const char* name;
    const char* tag;
    uint64_t key;
  };
  const PsCase kPsCases[] = {
      {"xCarPaintCustomizable__PS_CarPaint.hlsl", "xCarPaintCustomizable__PS_CarPaint", "PS_CarPaint", sp::kCarPaint.key},
      {"xAmbientCarPaint__PSAmbientCarPaint.hlsl", "xAmbientCarPaint__PSAmbientCarPaint", "PSAmbientCarPaint", sp::kTrafficPaint.key},
  };

  for (const auto& c : kPsCases) {
    const fs::path p = cars_dir / c.file;
    if (!fs::exists(p)) continue;
    const std::string orig = EnsureCurrentSharedHeader(ReadFile(p));
    sp::VariantShader s;
    s.name = c.name;
    s.key = c.key;
    const auto run_sr = [&](const std::string& in_hlsl, const sp::StageContext& ctx) {
      return c.key == sp::kTrafficPaint.key ? sp::TransformCarSelfReflTrafficHlsl(s, in_hlsl, ctx)
                                            : sp::TransformCarSelfReflHlsl(s, in_hlsl, ctx);
    };

    // Solo car_paint
    {
      sp::StageContext ctx;
      ctx.constants_offset = 608;
      ctx.constants_bytes = 64;
      const auto r = sp::TransformCarPaintHlsl(s, orig, ctx);
      Check(r.ok, std::string(c.tag) + " solo: " + r.error);
      if (r.ok) emit(std::string(c.tag) + "_paint.hlsl", r.hlsl);
    }
    // car_selfrefl + car_paint
    {
      sp::StageContext sr_ctx;
      sr_ctx.constants_offset = 608;
      sr_ctx.constants_bytes = 112;
      const auto r_sr = run_sr(orig, sr_ctx);
      Check(r_sr.ok, std::string(c.tag) + " car_selfrefl: " + r_sr.error);
      if (r_sr.ok) {
        sp::StageContext cp_ctx;
        cp_ctx.constants_offset = 608 + 112;
        cp_ctx.constants_bytes = 64;
        const auto r = sp::TransformCarPaintHlsl(s, r_sr.hlsl, cp_ctx);
        Check(r.ok, std::string(c.tag) + " car_selfrefl+car_paint: " + r.error);
        if (r.ok) emit(std::string(c.tag) + "_sr_paint.hlsl", r.hlsl);
      }
    }
    // car_selfrefl + gbuffer + car_paint
    if (!gb_helper.empty()) {
      sp::StageContext sr_ctx;
      sr_ctx.constants_offset = 608;
      sr_ctx.constants_bytes = 112;
      const auto r_sr = run_sr(orig, sr_ctx);
      Check(r_sr.ok, std::string(c.tag) + " chain car_selfrefl: " + r_sr.error);
      if (r_sr.ok) {
        sp::StageContext gb_ctx;
        gb_ctx.constants_offset = 608 + 112;
        gb_ctx.constants_bytes = 48;
        const auto r_gb = sp::TransformGBufferCarsHlsl(s, r_sr.hlsl, gb_helper, gb_ctx, 3);
        Check(r_gb.ok, std::string(c.tag) + " chain gbuffer: " + r_gb.error);
        if (r_gb.ok) {
          sp::StageContext cp_ctx;
          cp_ctx.constants_offset = 608 + 112 + 48;
          cp_ctx.constants_bytes = 64;
          const auto r = sp::TransformCarPaintHlsl(s, r_gb.hlsl, cp_ctx);
          Check(r.ok, std::string(c.tag) + " chain car_selfrefl+gbuffer+car_paint: " + r.error);
          if (r.ok) {
            Check(r.hlsl.find("oC1 = GbRt1Encode(carPaintN);") != std::string::npos,
                  std::string(c.tag) + " forwards raindrop normal into G-buffer RT1");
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
