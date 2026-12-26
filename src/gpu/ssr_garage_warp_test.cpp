// Which reflection receivers in the garage take the environment probe for the rays that found nothing (hlsl/ssr_common.hlsli
// SsrEnvStandsIn), run as compiled HLSL. A car's paint and rims take only what the screen shows; the floor takes nothing at all.
#include "warp_shader_harness.h"

namespace {
constexpr char kShader[] = R"(
#include "ssr_common.hlsli"
StructuredBuffer<uint> input_bits : register(t0);
RWStructuredBuffer<uint> output_bits : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const uint i = id.x * 2;
  const uint kind = input_bits[i];
  const uint frame = input_bits[i + 1] != 0u ? SSR_FRAME_GARAGE : 0u;
  const uint classes[5] = {uint(GB_CLASS_PAINT), uint(GB_CLASS_CHROME), uint(GB_CLASS_GARAGE_FLOOR), uint(GB_CLASS_GLASS), uint(GB_CLASS_ROAD)};
  const uint flags = kind < 2u ? uint(GB_FLAG_VEHICLE) : uint(GB_FLAG_SSR);
  output_bits[id.x * 2] = SsrEnvStandsIn(classes[kind], frame) ? 1u : 0u;
  output_bits[id.x * 2 + 1] = uint(round(100.0f * SsrReceiverGain(classes[kind], flags, frame)));
}
)";

struct Case {
  const char* name;
  uint32_t input[2];     // receiver kind, in the garage
  uint32_t expected[2];  // the probe stands in for missed rays, the receiver's share of the term in percent
};
constexpr Case cases[] = {
    {"garage car paint", {0, 1}, {0, 35}},   {"garage rim", {1, 1}, {0, 35}},
    {"garage floor", {2, 1}, {1, 0}},        {"garage glass", {3, 1}, {1, 70}},
    {"car paint outdoors", {0, 0}, {1, 0}},  {"rim outdoors", {1, 0}, {1, 0}},
    {"road outdoors", {4, 0}, {1, 100}},     {"glass outdoors", {3, 0}, {1, 70}},
};
constexpr size_t count = sizeof(cases) / sizeof(cases[0]);
}  // namespace

int main(int argc, char** argv) {
  try {
    const warp_test::fs::path gpu = argc > 1 ? warp_test::fs::path(argv[1]) : warp_test::fs::path(__FILE__).parent_path();
    std::vector<uint32_t> input(count * 2), output(count * 2);
    for (size_t i = 0; i < count; ++i)
      for (size_t j = 0; j < 2; ++j) input[i * 2 + j] = cases[i].input[j];
    if (!warp_test::Run(gpu, kShader, input, output, uint32_t(count))) {
      std::printf("SKIP: WARP or shader model 6.0 unavailable\n");
      return 0;
    }
    unsigned checks = 0, failed = 0;
    for (size_t i = 0; i < count; ++i) {
      for (size_t j = 0; j < 2; ++j) {
        const bool ok = output[i * 2 + j] == cases[i].expected[j];
        ++checks;
        failed += !ok;
        std::printf("%s: %s %s got %u expected %u\n", ok ? "PASS" : "FAIL", cases[i].name, j ? "share" : "probe stands in",
                    unsigned(output[i * 2 + j]), unsigned(cases[i].expected[j]));
      }
    }
    std::printf("%u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
  } catch (const std::exception& e) {
    std::printf("FAIL: %s\n", e.what());
    return 1;
  }
}
