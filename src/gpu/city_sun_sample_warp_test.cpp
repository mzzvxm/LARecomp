// Exercise the production SIGMA ray selection with a recording trace on WARP.
#include "warp_shader_harness.h"

#include <cmath>
#include <cstring>

namespace {
constexpr char kShader[] = R"(
#include "city_rt_shadow_noise.hlsli"
static const float kTwoPi = 6.283185307179586;
static const float kGolden = 0.6180339887;
static const float kMinAbove = 0.08;
#include "city_rt_sun_sample.hlsli"
struct TestPush { uint4 noise; float4 light; };
static TestPush g_push;
static float3 traced;
float NearestSunHit(float3 origin, float3 direction, float3 normal, float lift, uint2 pixel, uint mask, float cone) {
  traced = direction;
  return 17.0;
}
#include "city_rt_sigma_sample.hlsli"
StructuredBuffer<uint> input_bits : register(t0);
RWStructuredBuffer<uint> output_bits : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint i = id.x * 4;
  g_push.noise = uint4(input_bits[i+2], 0, input_bits[i+3], 0);
  g_push.light = float4(0, 0, 1, 0.1);
  float hit = SigmaSunHit(float3(0,0,0), float3(0,0,1), float3(0,0,1), 0,
                          uint2(input_bits[i], input_bits[i+1]), 1, 0);
  output_bits[i] = asuint(traced.x);
  output_bits[i+1] = asuint(traced.y);
  output_bits[i+2] = asuint(traced.z);
  output_bits[i+3] = asuint(hit);
}
)";

float AsFloat(uint32_t value) {
  float result;
  std::memcpy(&result, &value, sizeof(result));
  return result;
}
}  // namespace

int main() {
  try {
    constexpr unsigned samples = 32;
    std::vector<uint32_t> input(samples * 4), output(samples * 4);
    for (unsigned i = 0; i < samples; ++i) {
      input[4*i] = 123;
      input[4*i+1] = 87;
      input[4*i+2] = i >= 16 ? 1u << 29 : 0;
      input[4*i+3] = i % 16;
    }
    const auto gpu = warp_test::fs::path(__FILE__).parent_path();
    if (!warp_test::Run(gpu, kShader, input, output, samples)) {
      std::printf("SKIP: WARP or shader model 6.0 unavailable\n");
      return 0;
    }
    unsigned failed = 0;
    for (unsigned i = 0; i < samples; ++i) {
      const float x = AsFloat(output[4*i]), y = AsFloat(output[4*i+1]);
      const float z = AsFloat(output[4*i+2]);
      const float length = std::sqrt(x*x + y*y + z*z);
      if (!(std::isfinite(length) && std::abs(length - 1.0f) < 1e-5f && z > 0 &&
            x*x + y*y > 1e-8f && x*x + y*y < 0.01f && AsFloat(output[4*i+3]) == 17.0f)) ++failed;
      if (i % 16 && output[4*i] == output[4*(i-1)] && output[4*i+1] == output[4*(i-1)+1]) ++failed;
    }
    std::printf("%u samples: %u failures (disc coverage and changing frame noise)\n", samples, failed);
    return failed ? 1 : 0;
  } catch (const std::exception& e) {
    std::printf("FAIL: %s\n", e.what());
    return 1;
  }
}
