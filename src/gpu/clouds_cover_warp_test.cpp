// Which march texels the clouds march (hlsl/clouds_cover.hlsli and clouds_keep.hlsli, the text itself), run on D3D12
// WARP over a synthetic depth buffer and compared with what the composite reads: every texel that a pixel showing cloud
// reads, and its neighbours the resolve reads, is marched; texels with only near scenery around them are not.
//   cmake --build <dir> --target larecomp_clouds_cover_warp_test, then run src/gpu/larecomp_clouds_cover_warp_test <src/gpu dir>.
#include <bit>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "warp_shader_harness.h"

namespace {

constexpr uint32_t kRenderW = 192, kRenderH = 120, kMarchW = 96, kMarchH = 60, kSamples = 2;
constexpr uint32_t kHeader = 4;  // words before the depth
constexpr float kNear = 0.5f, kFloor = 800.0f, kTanX = 1.0f, kTanY = 0.6f;

// View depth in metres per sample, 0 = sky: open sky at the top, near buildings below it with a one pixel gap and a
// one sample gap, mountains farther than any cloud on the right, a road at the bottom.
float Metres(uint32_t x, uint32_t y, uint32_t s) {
  if (y < 30) return 0.0f;
  if (x == 40 && y == 70) return 0.0f;
  if (x == 100 && y == 90 && s == 1) return 0.0f;
  if (x >= 160 && y < 60) return 5000.0f;
  return y > 100 ? 8.0f : 60.0f;
}

bool Open(uint32_t x, uint32_t y) {
  const float nx = ((x + 0.5f) / kRenderW * 2.0f - 1.0f) * kTanX;
  const float ny = (1.0f - (y + 0.5f) / kRenderH * 2.0f) * kTanY;
  const float cos_fwd = 1.0f / std::sqrt(1.0f + nx * nx + ny * ny);
  for (uint32_t s = 0; s < kSamples; ++s) {
    const float z = Metres(x, y, s);
    if (z == 0.0f || z >= kFloor * cos_fwd) return true;
  }
  return false;
}

const char* kCover = R"(
ByteAddressBuffer g_in : register(t0);
RWByteAddressBuffer g_out : register(u0);
#define CLOUD_DEPTH(p, s) asfloat(g_in.Load((4u + ((uint((p).y) * 192u + uint((p).x)) * 2u + (s))) * 4u))
#include "clouds_cover.hlsli"
[numthreads(1, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
  const uint2 t = uint2(id.x % 96u, id.x / 96u);
  const float4 lin = float4(1.0f, 1.0f, asfloat(g_in.Load(0)), 0.0f);
  const float4 view = float4(asfloat(g_in.Load(4)), asfloat(g_in.Load(8)), asfloat(g_in.Load(12)), 0.0f);
  g_out.Store(id.x * 4u, CloudTexelShows(t, uint2(96u, 60u), uint2(192u, 120u), 2u, lin, view) ? 1u : 0u);
}
)";

const char* kKeep = R"(
ByteAddressBuffer g_in : register(t0);
RWByteAddressBuffer g_out : register(u0);
#define CLOUD_MASK(q) float(g_in.Load((uint((q).y) * 96u + uint((q).x)) * 4u))
#include "clouds_cover.hlsli"
#include "clouds_keep.hlsli"
[numthreads(1, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
  g_out.Store(id.x * 4u, CloudTexelKept(int2(id.x % 96u, id.x / 96u), int2(96, 60)) ? 1u : 0u);
}
)";

}  // namespace

int main(int argc, char** argv) {
  try {
    namespace w = warp_test;
    const w::fs::path gpu = argc > 1 ? w::fs::path(argv[1]) : w::fs::path(__FILE__).parent_path();
    std::vector<uint32_t> in(kHeader + kRenderW * kRenderH * kSamples);
    in[0] = std::bit_cast<uint32_t>(kNear);
    in[1] = std::bit_cast<uint32_t>(kTanX);
    in[2] = std::bit_cast<uint32_t>(kTanY);
    in[3] = std::bit_cast<uint32_t>(kFloor);
    for (uint32_t y = 0; y < kRenderH; ++y)
      for (uint32_t x = 0; x < kRenderW; ++x)
        for (uint32_t s = 0; s < kSamples; ++s) {
          const float z = Metres(x, y, s);
          in[kHeader + (y * kRenderW + x) * kSamples + s] = std::bit_cast<uint32_t>(z == 0.0f ? 0.0f : kNear / z);
        }
    std::vector<uint32_t> mask(kMarchW * kMarchH), kept(kMarchW * kMarchH);
    if (!w::Run(gpu, kCover, in, mask, kMarchW * kMarchH) || !w::Run(gpu, kKeep, mask, kept, kMarchW * kMarchH)) {
      std::puts("SKIPPED: no WARP with shader model 6.0");
      return 0;
    }
    // What the composite's 2x2 upsample of each open pixel reads, and the resolve's 3x3 around those.
    std::vector<bool> needed(kMarchW * kMarchH), near_open(kMarchW * kMarchH);
    for (uint32_t y = 0; y < kRenderH; ++y)
      for (uint32_t x = 0; x < kRenderW; ++x) {
        if (!Open(x, y)) continue;
        const int bx = int(std::floor((x + 0.5f) / kRenderW * kMarchW - 0.5f));
        const int by = int(std::floor((y + 0.5f) / kRenderH * kMarchH - 0.5f));
        const auto mark = [&](std::vector<bool>& set, int lo, int hi) {
          for (int ty = by + lo; ty <= by + hi; ++ty)
            for (int tx = bx + lo; tx <= bx + hi; ++tx)
              if (tx >= 0 && ty >= 0 && tx < int(kMarchW) && ty < int(kMarchH)) set[ty * kMarchW + tx] = true;
        };
        mark(needed, -1, 2);
        mark(near_open, -5, 6);
      }
    uint32_t missing = 0, extra = 0, skipped = 0;
    for (uint32_t i = 0; i < kMarchW * kMarchH; ++i) {
      missing += needed[i] && !kept[i];
      extra += !near_open[i] && kept[i];
      skipped += !kept[i];
    }
    const bool ok = !missing && !extra && skipped > kMarchW * kMarchH / 4;
    std::printf("%s: %u texels read by the composite or the resolve not marched, %u marched far from anything, %u of %u left out\n",
                ok ? "PASS" : "FAIL", missing, extra, skipped, kMarchW * kMarchH);
    return ok ? 0 : 1;
  } catch (const std::exception& e) {
    std::printf("FAIL: %s\n", e.what());
    return 1;
  }
}
