// Check the combined selector against the independently tested curve entry points.
#include "warp_shader_harness.h"
#include "hdr_tonemap_rules.h"
#include "shaderpack/variants/tone_curve_sources.h"

#include <array>
#include <bit>
#include <cmath>
#include <fstream>
#include <iterator>

namespace {
static_assert(uint32_t(mcla::gpu::hdr_tonemap_rules::ToneCurve::kGame) == 0);
static_assert(uint32_t(mcla::gpu::hdr_tonemap_rules::ToneCurve::kGt7) == 1);
static_assert(uint32_t(mcla::gpu::hdr_tonemap_rules::ToneCurve::kAces) == 2);
static_assert(uint32_t(mcla::gpu::hdr_tonemap_rules::ToneCurve::kAgx) == 3);
constexpr char kShader[] = R"(
StructuredBuffer<uint> inputs : register(t0);
RWStructuredBuffer<uint> outputs : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint i = id.x * 9;
  float3 color = asfloat(uint3(inputs[i], inputs[i+1], inputs[i+2]));
  uint choice = inputs[i+3];
  float grey = asfloat(inputs[i+4]), peak = asfloat(inputs[i+5]);
  float paper = asfloat(inputs[i+6]), exposure = asfloat(inputs[i+7]);
  float white_squared = asfloat(inputs[i+8]);
  float3 selected = SelectToneCurve(color, choice, grey, peak, paper, exposure);
  float3 draw = SelectToneCurveForDraw(color, float4(float(choice), peak, paper, exposure));
  float3 direct = choice == 1 ? ToneGt7(color, exposure, peak, paper)
                : choice == 2 ? ToneAces(color, grey, peak)
                : choice == 3 ? ToneAgx(color, exposure, peak) : color;
  for (uint c = 0; c < 3; ++c) {
    outputs[id.x * 9 + c] = asuint(selected[c]);
    outputs[id.x * 9 + c + 3] = asuint(direct[c]);
    outputs[id.x * 9 + c + 6] = asuint(draw[c]);
  }
}
)";

uint32_t Bits(double value) { return std::bit_cast<uint32_t>(float(value)); }
}  // namespace

int main(int argc, char** argv) {
  try {
    namespace rules = mcla::gpu::hdr_tonemap_rules;
    const auto gpu = argc > 1 ? warp_test::fs::path(argv[1]) : warp_test::fs::path(__FILE__).parent_path();
    const auto read = [&](const char* name) {
      std::ifstream file(gpu / "hlsl" / name, std::ios::binary);
      return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    };
    std::string shader, error;
    if (!larecomp::shaderpack::FlattenToneCurveSources(read("tone_curve_select.hlsli"), read("tone_curve_gt7.hlsli"),
        read("tone_curve_aces.hlsli"), read("tone_curve_agx.hlsli"), &shader, &error)) {
      std::printf("FAIL: tone sources: %s\n", error.c_str());
      return 1;
    }
    shader += kShader;
    std::vector<uint32_t> input;
    for (double peak : {1.0, 4.0}) for (double white_squared : {1.0, 4.0, 16.0}) for (double brightness : {0.5, 1.0, 2.0})
      for (const auto color : {std::array{0.18, 0.18, 0.18},
                                                             std::array{4.0, 0.1, 0.02}}) {
      const double game_input = 0.18 * brightness;
      const double grey = game_input * (1 + game_input / white_squared) / (1 + game_input);
      for (uint32_t choice = 0; choice <= 4; ++choice) {
        const double paper = peak == 1.0 ? 100.0 : 200.0;
        rules::ToneCurveConstants constants{};
        if (choice >= 1 && choice <= 3 &&
            !rules::MakeToneCurveConstants(static_cast<rules::ToneCurve>(choice), white_squared, peak, paper, &constants, brightness)) {
          std::puts("FAIL: could not calibrate tone constants");
          return 1;
        }
        for (double x : color) input.push_back(Bits(x));
        input.push_back(choice); input.push_back(Bits(grey)); input.push_back(Bits(peak));
        input.push_back(Bits(paper));
        input.push_back(Bits(choice >= 1 && choice <= 3 ? constants.calibration : 1.0));
        input.push_back(Bits(white_squared));
      }
    }
    const size_t cases = input.size() / 9;
    std::vector<uint32_t> output(cases * 9);
    if (!warp_test::Run(gpu, shader.c_str(), input, output, uint32_t(cases))) {
      std::puts("SKIP: WARP or shader model 6.0 unavailable; 0 checks");
      return 0;
    }
    unsigned checks = 0, failed = 0;
    for (size_t i = 0; i < cases; ++i) for (size_t c = 0; c < 3; ++c) {
      const float selected = std::bit_cast<float>(output[i*9+c]);
      const float direct = std::bit_cast<float>(output[i*9+c+3]);
      const float draw = std::bit_cast<float>(output[i*9+c+6]);
      ++checks;
      if (!std::isfinite(selected) || std::abs(selected - direct) > 1e-6f) {
        ++failed; std::printf("FAIL: selector case %zu channel %zu\n", i, c);
      }
      ++checks;
      if (!std::isfinite(draw) || std::abs(draw - direct) > 1e-5f) {
        ++failed; std::printf("FAIL: draw constants case %zu channel %zu\n", i, c);
      }
      const uint32_t choice = input[i * 9 + 3];
      const float grey = std::bit_cast<float>(input[i * 9 + 4]);
      if (std::bit_cast<float>(input[i * 9]) == float(0.18) && choice >= 1 && choice <= 3) {
        ++checks;
        if (std::abs(selected - grey) > 0.001) {
          ++failed; std::printf("FAIL: calibrated grey case %zu channel %zu\n", i, c);
        }
      }
    }
    std::printf("Tone selector: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
  } catch (const std::exception& e) { std::printf("FAIL: %s\n", e.what()); return 1; }
}
