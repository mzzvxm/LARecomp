// Exercise the HLSL implementation, including its bit tests and select path.
#include "warp_shader_harness.h"

namespace {
constexpr char kShader[] = R"(
#include "nan_guard.hlsli"
StructuredBuffer<uint> input_bits : register(t0);
RWStructuredBuffer<uint> output_bits : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint i = id.x * 3;
  float3 v = asfloat(uint3(input_bits[i], input_bits[i + 1], input_bits[i + 2]));
  float3 finite = NgFinite3(v);
  float3 held = NgHeld3(v, 2.0f);
  for (uint c = 0; c < 3; ++c) {
    output_bits[id.x * 6 + c] = asuint(finite[c]);
    output_bits[id.x * 6 + 3 + c] = asuint(held[c]);
  }
}
)";

struct Pattern { uint32_t bits; const char* name; };
constexpr Pattern patterns[] = {
    {0x7f800001, "+sNaN low"}, {0x7fffffff, "+NaN high"}, {0x7fc12345, "+qNaN payload"},
    {0xff800001, "-sNaN low"}, {0xffffffff, "-NaN high"}, {0xffc12345, "-qNaN payload"},
    {0x7f800000, "+infinity"}, {0xff800000, "-infinity"},
    {0x7f7fffff, "+largest"}, {0xff7fffff, "-largest"},
    {0x00000000, "+zero"}, {0x80000000, "-zero"},
    {0x3f800000, "+one"}, {0xbf800000, "-one"}, {0x40000000, "cap"}, {0x40400000, "above cap"},
};
constexpr size_t count = sizeof(patterns) / sizeof(patterns[0]);

uint32_t Finite(uint32_t bits) {
  return (bits & 0x7f800000u) == 0x7f800000u ? 0 : bits;
}
uint32_t Held(uint32_t bits) {
  const uint32_t magnitude = bits & 0x7fffffffu;
  if (magnitude > 0x7f800000u || (bits & 0x80000000u)) return 0;
  return magnitude > 0x40000000u ? 0x40000000u : bits;
}
bool Equal(uint32_t actual, uint32_t expected) {
  return actual == expected || ((actual & 0x7fffffffu) == 0 && (expected & 0x7fffffffu) == 0);
}
}  // namespace

int main(int argc, char** argv) {
  try {
    const warp_test::fs::path gpu = argc > 1 ? warp_test::fs::path(argv[1]) : warp_test::fs::path(__FILE__).parent_path();
    std::vector<uint32_t> input(count * 3), output(count * 6);
    for (size_t i = 0; i < count; ++i)
      for (size_t channel = 0; channel < 3; ++channel) input[i * 3 + channel] = patterns[(i + channel * 5) % count].bits;
    if (!warp_test::Run(gpu, kShader, input, output, uint32_t(count))) {
      std::printf("SKIP: WARP or shader model 6.0 unavailable\n");
      return 0;
    }
    unsigned checks = 0, failed = 0;
    for (size_t i = 0; i < count; ++i) {
      for (size_t channel = 0; channel < 3; ++channel) {
        const Pattern& p = patterns[(i + channel * 5) % count];
        for (size_t op = 0; op < 2; ++op) {
          uint32_t expected = op ? Held(p.bits) : Finite(p.bits);
          uint32_t got = output[i * 6 + op * 3 + channel];
          bool ok = Equal(got, expected);
          ++checks;
          failed += !ok;
          std::printf("%s: %s %s channel %zu got %08x expected %08x\n", ok ? "PASS" : "FAIL", op ? "NgHeld3" : "NgFinite3",
                      p.name, channel, unsigned(got), unsigned(expected));
        }
      }
    }
    std::printf("%u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
  } catch (const std::exception& e) {
    std::printf("FAIL: %s\n", e.what());
    return 1;
  }
}
