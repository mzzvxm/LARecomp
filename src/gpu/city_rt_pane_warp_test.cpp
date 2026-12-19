// The player's windows and the city's sun trace on the D3D12 software adapter: hlsl/city_rt_pane.hlsli (PaneSeenThrough, with the box test, the pixel's position, the ray's direction and its reach)
// and the pass's own wrapper that reads the push block (SeenThroughPane in hlsl/city_rt_shadow_cs.hlsl, with the push block's struct and the flag's constant: their text is taken from that file
// here, so the wrapper that runs is the one the pass has) compiled with the shader compiler and run as a compute shader over the cases of city_rt_pane_cases.h, whose answers are known by what
// each case is. A ray query does not run on the software adapter, so the ray the decision casts (PaneCast) is a stand-in here: it counts its calls, checks the direction, the start and the reach it
// is given against what the pixel's picture says they must be, and returns the case's nearest part. The real PaneCast is a ray query with these arguments (city_rt_pane_test.cpp holds its text).
//
//   build: cmake --build <dir> --target larecomp_city_rt_pane_warp_test, then run it [<src/gpu dir>] (exit 0 = passed; it prints SKIP and exits 0 where the software adapter is not there).

#include "warp_shader_harness.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "city_rt_pane_cases.h"
#include "city_rt_shadow_rules.h"

namespace {
namespace cases = city_rt_pane_cases;

constexpr uint32_t kRow = 40;     // words a case takes in
constexpr uint32_t kOutRow = 4;   // words a case gives out: the answer, the casts, what was wrong with the ray, the reach

// The pieces of the pass's shader this test runs, from the shader file: the push block's struct, the flag's constant and the wrapper.
std::string Piece(const std::string& text, const std::string& begin, const std::string& end) {
  const size_t from = text.find(begin);
  if (from == std::string::npos) throw std::runtime_error("city_rt_shadow_cs.hlsl has no '" + begin + "'");
  const size_t to = text.find(end, from);
  if (to == std::string::npos) throw std::runtime_error("city_rt_shadow_cs.hlsl: no '" + end + "' after '" + begin + "'");
  return text.substr(from, to + end.size() - from);
}

std::string ShaderText(const std::string& pass) {
  const std::string push = Piece(pass, "struct CityRtShadowPush", "\n};\n");
  const std::string flag = Piece(pass, "static const uint kFlagPaneBox", ";\n");
  const std::string wrapper = Piece(pass, "bool SeenThroughPane(", "\n}\n");
  return R"(
#define CAR_RT_FLAG_SEE_THROUGH 0x400
#include "city_rt_pane.hlsli"
)" + push + "static CityRtShadowPush g_push;\n" + flag + R"(
static uint g_calls;
static uint g_bad;
static float3 g_want_direction;
static float g_want_reach;
static bool g_hit;
static float g_hit_t;
static uint g_hit_flags;

PaneHit PaneCast(float3 direction, float tmin, float tmax)
{
    g_calls += 1u;
    if (abs(direction.x - g_want_direction.x) > 2e-5 || abs(direction.y - g_want_direction.y) > 2e-5 || abs(direction.z - g_want_direction.z) > 2e-5)
    {
        g_bad |= 1u;
    }
    if (tmin != kPaneTMin)
    {
        g_bad |= 2u;
    }
    if (abs(tmax - g_want_reach) > 1e-4 * max(1.0, g_want_reach))
    {
        g_bad |= 4u;
    }
    PaneHit found;
    found.hit = g_hit;
    found.t = g_hit_t;
    found.flags = g_hit_flags;
    return found;
}

)" + wrapper + R"(
StructuredBuffer<uint> input_bits : register(t0);
RWStructuredBuffer<uint> output_bits : register(u0);

[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x * 40;
    g_push.slots = uint4(input_bits[i], input_bits[i + 1], input_bits[i + 2], input_bits[i + 3]);
    g_push.car_centre = float4(asfloat(input_bits[i + 4]), asfloat(input_bits[i + 5]), asfloat(input_bits[i + 6]), asfloat(input_bits[i + 7]));
    g_push.car_frame = uint4(input_bits[i + 8], input_bits[i + 9], input_bits[i + 10], input_bits[i + 11]);
    g_push.bounds_min = float4(asfloat(input_bits[i + 12]), asfloat(input_bits[i + 13]), asfloat(input_bits[i + 14]), asfloat(input_bits[i + 15]));
    g_push.bounds_max = float4(asfloat(input_bits[i + 16]), asfloat(input_bits[i + 17]), asfloat(input_bits[i + 18]), asfloat(input_bits[i + 19]));
    g_push.lens = float4(asfloat(input_bits[i + 20]), asfloat(input_bits[i + 21]), asfloat(input_bits[i + 22]), asfloat(input_bits[i + 23]));
    const uint2 pixel = uint2(input_bits[i + 24], input_bits[i + 25]);
    const uint2 size = uint2(g_push.slots.y, g_push.slots.z);
    const float t = asfloat(input_bits[i + 26]);
    g_calls = 0u;
    g_bad = 0u;
    g_hit = input_bits[i + 27] != 0u;
    g_hit_t = asfloat(input_bits[i + 28]);
    g_hit_flags = input_bits[i + 29];
    g_want_direction = float3(asfloat(input_bits[i + 30]), asfloat(input_bits[i + 31]), asfloat(input_bits[i + 32]));
    g_want_reach = asfloat(input_bits[i + 33]);
    const bool answer = SeenThroughPane(pixel, size, t);
    output_bits[id.x * 4] = answer ? 1u : 0u;
    output_bits[id.x * 4 + 1] = g_calls;
    output_bits[id.x * 4 + 2] = g_bad;
    output_bits[id.x * 4 + 3] = asuint(PaneReach(t));
}
)";
}

uint32_t Bits(float value) {
  uint32_t result;
  std::memcpy(&result, &value, sizeof(result));
  return result;
}
float AsFloat(uint32_t value) {
  float result;
  std::memcpy(&result, &value, sizeof(result));
  return result;
}
}  // namespace

int main(int argc, char** argv) {
  try {
    warp_test::fs::path gpu = warp_test::fs::path(__FILE__).parent_path();
    if (argc > 1) gpu = argv[1];
    std::ifstream in_pass(gpu / "hlsl/city_rt_shadow_cs.hlsl", std::ios::binary);
    const std::string pass((std::istreambuf_iterator<char>(in_pass)), std::istreambuf_iterator<char>());
    const std::string shader_text = ShaderText(pass);
    // the cases, then the depths the reach is read at (the cases' own depths cover the reach's use; these cover its range)
    const int count = cases::kCaseCount + cases::kReachCount;
    std::vector<uint32_t> input(size_t(count) * kRow, 0u), output(size_t(count) * kOutRow, 0u);
    const uint32_t other_flags = 0x1000F0F5u;  // bits the pass's flags carry that are not the window rule's: they must not turn it on or off
    for (int n = 0; n < cases::kCaseCount; ++n) {
      const cases::Case& c = cases::kCases[n];
      const cases::Prepared in = cases::Prepare(c);
      uint32_t* row = &input[size_t(n) * kRow];
      row[0] = 77u;  // the depth image's slot
      row[1] = uint32_t(cases::kWidth);
      row[2] = uint32_t(cases::kHeight);
      row[3] = other_flags | (c.usable ? mcla::gpu::city_rt_shadow::kFlagPaneBox : 0u);
      for (int k = 0; k < 4; ++k) {
        row[4 + k] = Bits(in.words.centre_half_x[k]);
        row[8 + k] = in.words.words[k];
      }
      // the push's bounds: a box that is not the car's (the selective rays' bounds, x y z), the frame's shift of the depth image's pixels in the fourth words
      row[12] = Bits(-31.0f);
      row[13] = Bits(-32.0f);
      row[14] = Bits(-33.0f);
      row[15] = Bits(cases::kJitterX);
      row[16] = Bits(41.0f);
      row[17] = Bits(42.0f);
      row[18] = Bits(43.0f);
      row[19] = Bits(cases::kJitterY);
      row[20] = Bits(cases::kTanX);
      row[21] = Bits(cases::kTanY);
      row[22] = Bits(346.0f);   // the rays' length
      row[23] = Bits(1234.0f);  // the range
      row[24] = uint32_t(in.pixel[0]);
      row[25] = uint32_t(in.pixel[1]);
      row[26] = Bits(in.t);
      row[27] = in.hit ? 1u : 0u;
      row[28] = Bits(in.hit_t);
      row[29] = in.hit_flags;
      for (int k = 0; k < 3; ++k) row[30 + k] = Bits(in.want_direction[k]);
      row[33] = Bits(in.want_reach);
    }
    for (int n = 0; n < cases::kReachCount; ++n) input[size_t(cases::kCaseCount + n) * kRow + 26] = Bits(cases::kReaches[n].t);
    if (!warp_test::Run(gpu, shader_text.c_str(), input, output, uint32_t(count))) {
      std::printf("SKIP: WARP or shader model 6.0 unavailable\n");
      return 0;
    }
    int failed = 0;
    for (int n = 0; n < cases::kCaseCount; ++n) {
      const cases::Case& c = cases::kCases[n];
      const bool answer = output[size_t(n) * kOutRow] != 0u;
      const uint32_t calls = output[size_t(n) * kOutRow + 1];
      const uint32_t bad = output[size_t(n) * kOutRow + 2];
      if (answer != c.expected) {
        ++failed;
        std::printf("FAILED: %s: the shader says %s, the answer is %s\n", c.name, answer ? "not traced" : "traced", c.expected ? "not traced" : "traced");
      }
      if ((calls > 0) != c.casts || calls > 1) {
        ++failed;
        std::printf("FAILED: %s: the ray is cast %u times, it should be %s\n", c.name, calls, c.casts ? "once" : "not at all");
      }
      if (bad != 0) {
        ++failed;
        std::printf("FAILED: %s: the ray the shader casts is not the pixel's, from the start, as far as the reach (%u)\n", c.name, bad);
      }
    }
    for (int n = 0; n < cases::kReachCount; ++n) {
      const float reach = AsFloat(output[size_t(cases::kCaseCount + n) * kOutRow + 3]);
      if (!(std::fabs(reach - cases::kReaches[n].reach) < 1e-4f * std::max(1.0f, cases::kReaches[n].t))) {
        ++failed;
        std::printf("FAILED: PaneReach(%g) is %g, the answer is %g\n", cases::kReaches[n].t, reach, cases::kReaches[n].reach);
      }
    }
    std::printf("city_rt_pane_warp_test: %d cases and %d depths: %d failures\n", cases::kCaseCount, cases::kReachCount, failed);
    return failed ? 1 : 0;
  } catch (const std::exception& e) {
    std::printf("FAIL: %s\n", e.what());
    return 1;
  }
}
