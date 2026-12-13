// Run the actual ACES HLSL against a double-precision CPU reference on WARP.
#include "warp_shader_harness.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>

namespace {
constexpr char kShader[] = R"(
#include "tone_curve_aces.hlsli"
StructuredBuffer<uint> inputs : register(t0);
RWStructuredBuffer<uint> outputs : register(u0);
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint i = id.x * 5;
  float3 rgb = asfloat(uint3(inputs[i], inputs[i+1], inputs[i+2]));
  float3 mapped = ToneAces(rgb, asfloat(inputs[i+3]), asfloat(inputs[i+4]));
  for (uint c = 0; c < 3; ++c) outputs[id.x * 3 + c] = asuint(mapped[c]);
}
)";
using V = std::array<double, 3>;
struct Case { V rgb; double grey; double peak; bool neutral; };
constexpr double kInput[3][3] = {{0.59719, 0.35458, 0.04823}, {0.07600, 0.90834, 0.01566}, {0.02840, 0.13383, 0.83777}};
constexpr double kOutput[3][3] = {{1.60475, -0.53108, -0.07367}, {-0.10208, 1.10813, -0.00605}, {-0.00327, -0.07276, 1.07602}};

V Matrix(const double (&matrix)[3][3], V v) {
  V out{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) out[i] += matrix[i][j] * v[j];
  return out;
}
double Fit(double x) {
  return (x * (x + 0.0245786) - 0.000090537) / (x * (0.983729 * x + 0.4329510) + 0.238081);
}
V Reference(const Case& test) {
  const double target = std::clamp(test.grey / std::max(test.peak, 1e-6), 0.0, 0.999999);
  double low = 0, high = 1;
  while (Fit(high) < target) high *= 2;
  for (int i = 0; i < 100; ++i) {
    double middle = (low + high) / 2;
    (Fit(middle) < target ? low : high) = middle;
  }
  V rgb = test.rgb;
  for (double& channel : rgb) channel = std::max(channel, 0.0) * ((low + high) / (2 * 0.18));
  rgb = Matrix(kInput, rgb);
  for (double& channel : rgb) channel = Fit(channel);
  rgb = Matrix(kOutput, rgb);
  for (double& channel : rgb) channel = std::clamp(channel, 0.0, 1.0) * std::max(test.peak, 0.0);
  return rgb;
}

// ICtCp hue uses absolute luminance: SDR paper white is 100 nits; the HDR
// fixture uses a 200-nit paper white, matching the GT7 fixture.
V Ictcp(V rgb, double paper_white) {
  for (double& channel : rgb) channel *= paper_white / 100.0;
  constexpr double to2020[3][3] = {{0.627404, 0.329283, 0.043313},
                                    {0.069097, 0.919540, 0.011362},
                                    {0.016391, 0.088013, 0.895595}};
  constexpr double lms[3][3] = {{1688.0/4096, 2146.0/4096, 262.0/4096},
                                 {683.0/4096, 2951.0/4096, 462.0/4096},
                                 {99.0/4096, 309.0/4096, 3688.0/4096}};
  V v = Matrix(lms, Matrix(to2020, rgb));
  for (double& x : v) {
    const double p = std::pow(std::max(x, 0.0) / 100.0, 2610.0 / 16384.0);
    x = std::pow((3424.0/4096 + (2413.0/128) * p) / (1 + (2392.0/128) * p), 2523.0/32);
  }
  return {(v[0]+v[1])/2, (6610*v[0]-13613*v[1]+7003*v[2])/4096,
          (17933*v[0]-17390*v[1]-543*v[2])/4096};
}
uint32_t Bits(double x) { return std::bit_cast<uint32_t>(float(x)); }
}  // namespace

int main(int argc, char** argv) {
  try {
    const warp_test::fs::path gpu = argc > 1 ? warp_test::fs::path(argv[1]) : warp_test::fs::path(__FILE__).parent_path();
    const double grey = 0.18 * (1 + 0.18 / 4) / 1.18;
    std::vector<Case> cases;
    for (double peak : {1.0, 4.0}) {
      cases.push_back({{0, 0, 0}, grey, peak, true});
      for (int i = 0; i <= 128; ++i) {
        double x = std::exp2(-16.0 + i * 28.0 / 128);
        cases.push_back({{x, x, x}, grey, peak, true});
      }
      cases.push_back({{0.18, 0.18, 0.18}, grey, peak, false});
      for (double white : {1.0, 16.0}) {
        const double target = 0.18 * (1 + 0.18 / white) / 1.18;
        cases.push_back({{0.18, 0.18, 0.18}, target, peak, false});
      }
      for (V color : {V{1,0,0}, V{0,1,0}, V{0,0,1}, V{1,1,0}, V{0,1,1}, V{1,0,1}})
        for (double scale : {0.18, 1.0, 4.0, 16.0, 64.0}) {
          for (double& c : color) c *= scale;
          cases.push_back({color, grey, peak, false});
          for (double& c : color) c /= scale;
        }
    }
    std::vector<uint32_t> input, output(cases.size() * 3);
    for (const Case& c : cases) {
      for (double x : c.rgb) input.push_back(Bits(x));
      input.push_back(Bits(c.grey)); input.push_back(Bits(c.peak));
    }
    if (!warp_test::Run(gpu, kShader, input, output, uint32_t(cases.size()))) {
      std::puts("SKIP: WARP or shader model 6.0 unavailable; 0 checks");
      return 0;
    }
    unsigned checks = 0, failed = 0, hues = 0;
    V previous{-1, -1, -1};
    double last_peak = 0, max_hue = 0, max_error = 0;
    const auto check = [&](bool ok, const char* name, size_t index) {
      ++checks; if (!ok) { ++failed; std::printf("FAIL: %s case %zu\n", name, index); }
    };
    check(Ictcp({1, 0, 0}, 200)[0] > Ictcp({1, 0, 0}, 100)[0],
          "ICtCp responds to paper white", cases.size());
    for (size_t i = 0; i < cases.size(); ++i) {
      const Case& c = cases[i];
      V got{}; for (int j = 0; j < 3; ++j) got[j] = std::bit_cast<float>(output[i*3+j]);
      V expected = Reference(c);
      for (int j = 0; j < 3; ++j) {
        double error = std::abs(got[j] - expected[j]); max_error = std::max(max_error, error);
        check(std::isfinite(got[j]) && error <= 0.0003 * c.peak, "CPU reference (tolerance 0.0003 of peak)", i);
        check(got[j] >= 0 && got[j] <= c.peak, "bounded output", i);
      }
      if (c.neutral) {
        if (c.peak != last_peak) { previous = {-1, -1, -1}; last_peak = c.peak; }
        for (int j = 0; j < 3; ++j) {
          check(got[j] + 1e-6 >= previous[j], "neutral monotonic", i); previous[j] = got[j];
        }
        if (c.rgb[0] == 0) check(got[0] == 0 && got[1] == 0 && got[2] == 0, "black", i);
        if (c.rgb[0] >= 4096) for (int j = 0; j < 3; ++j)
          check(std::abs(got[j] - c.peak) <= 1e-4 * c.peak, "reaches peak", i);
      } else if (c.rgb[0] == 0.18 && c.rgb[1] == 0.18 && c.rgb[2] == 0.18) {
        for (int j = 0; j < 3; ++j) check(std::abs(got[j] - c.grey) < 0.0003 * c.peak, "matched mid-grey", i);
      } else {
        const double paper_white = c.peak == 1.0 ? 100.0 : 200.0;
        V a = Ictcp(c.rgb, paper_white), b = Ictcp(got, paper_white);
        const double chroma_a = std::hypot(a[1], a[2]), chroma_b = std::hypot(b[1], b[2]);
        if (chroma_a >= 0.02 && chroma_b >= 0.02) {
          double angle = std::atan2(a[1]*b[2] - a[2]*b[1], a[1]*b[1] + a[2]*b[2]);
          double degrees = std::abs(angle) * 180.0 / std::numbers::pi;
          max_hue = std::max(max_hue, degrees); ++hues;
          // CPU reference: 53.902 degrees; 60 is a regression limit, not visual approval.
          check(degrees <= 60.0, "ICtCp hue drift (chroma >= 0.02, limit 60 degrees)", i);
        }
      }
    }
    check(hues > 0, "nonempty hue samples", cases.size());
    std::printf("ACES: %u checks, %u failed; max reference error %.8f; ICtCp max hue drift %.3f degrees over %u samples (chroma >= 0.02, limit 60 degrees)\n",
                checks, failed, max_error, max_hue, hues);
    return failed ? 1 : 0;
  } catch (const std::exception& e) { std::printf("FAIL: %s\n", e.what()); return 1; }
}
