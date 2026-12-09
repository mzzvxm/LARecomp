// Compiled HLSL checks for the sky colour guard and first-ray share.
#include "warp_shader_harness.h"

namespace {
constexpr char kShader[] = R"(
#include "ssr_rt_common.hlsli"
StructuredBuffer<uint> input_bits : register(t0);
RWStructuredBuffer<uint> output_bits : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint i = id.x * 6;
  float3 sky = asfloat(uint3(input_bits[i], input_bits[i + 1], input_bits[i + 2]));
  // The expression used by SsrRtSkyTerm; this fixture does not call that pass.
  float3 colour = clamp(NgFinite3(sky), 0.0f, 2.0f);
  output_bits[id.x * 4] = asuint(colour.x);
  output_bits[id.x * 4 + 1] = asuint(colour.y);
  output_bits[id.x * 4 + 2] = asuint(colour.z);
  output_bits[id.x * 4 + 3] = asuint(SsrRtFirstRayShare(asfloat(input_bits[i + 3]),
                                                        asfloat(input_bits[i + 4]), input_bits[i + 5]));
}
)";

struct Case {
  const char* name;
  uint32_t input[6];  // sky RGB, first confidence, total confidence, ray count
  uint32_t expected[4];
};
constexpr Case cases[] = {
    // The first confidence is one float below 1; adding 1 can round the sum to 2.
    {"signed NaNs", {0x7f800001, 0xffc12345, 0x7fffffff, 0x3f7fffff, 0x40000000, 2}, {0, 0, 0, 0}},
    {"infinities", {0x7f800000, 0xff800000, 0x3f800000, 0x3f800000, 0x40000000, 2}, {0, 0, 0x3f800000, 0}},
    {"finite extremes", {0x7f7fffff, 0xff7fffff, 0x40000000, 0x3e800000, 0x3f800000, 2},
     {0x40000000, 0, 0x40000000, 0x3f400000}},
    {"positive and negative", {0x3f000000, 0xbf800000, 0x40400000, 0x3f000000, 0x3fc00000, 2},
     {0x3f000000, 0, 0x40000000, 0x3f800000}},
    {"above confidence", {0, 0x80000000, 0x3f800000, 0x3f400000, 0x40400000, 2}, {0, 0, 0x3f800000, 0}},
    {"no confidence", {0x40000000, 0x3f800000, 0, 0, 0, 2}, {0x40000000, 0x3f800000, 0, 0x3f000000}},
};
constexpr size_t count = sizeof(cases) / sizeof(cases[0]);
bool Same(uint32_t actual, uint32_t expected) {
  return actual == expected || ((actual & 0x7fffffffu) == 0 && (expected & 0x7fffffffu) == 0);
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const warp_test::fs::path gpu = argc > 1 ? warp_test::fs::path(argv[1]) : warp_test::fs::path(__FILE__).parent_path();
    std::vector<uint32_t> input(count * 6), output(count * 4);
    for (size_t i = 0; i < count; ++i)
      for (size_t j = 0; j < 6; ++j) input[i * 6 + j] = cases[i].input[j];
    if (!warp_test::Run(gpu, kShader, input, output, uint32_t(count))) {
      std::printf("SKIP: WARP or shader model 6.0 unavailable\n");
      return 0;
    }
    unsigned checks = 0, failed = 0;
    for (size_t i = 0; i < count; ++i) {
      for (size_t j = 0; j < 4; ++j) {
        uint32_t got = output[i * 4 + j], expected = cases[i].expected[j];
        bool ok = Same(got, expected);
        ++checks;
        failed += !ok;
        std::printf("%s: %s %s got %08x expected %08x\n", ok ? "PASS" : "FAIL", cases[i].name,
                    j == 3 ? "first ray share" : (j == 0 ? "sky R" : j == 1 ? "sky G" : "sky B"),
                    unsigned(got), unsigned(expected));
      }
    }
    std::printf("%u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
  } catch (const std::exception& e) {
    std::printf("FAIL: %s\n", e.what());
    return 1;
  }
}
