// Check of the HDR frame's compose in the present (hlsl/hdr_compose.hlsli, present_ps.hlsl's
// kComposeLayers, hdr_scene.h). A program of its own: it needs no renderer, no ReXGlue and no GPU,
// and exits 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_hdr_compose_test     (src/gpu/CMakeLists.txt)
//   <build dir>/src/gpu/larecomp_hdr_compose_test
//   (or: clang++ -std=c++20 -O1 hdr_compose_test.cpp -o hdr_compose_test.exe)
//
// What it holds: the present used to read a float16 image the compose pass wrote
// (frame_layers_ps.hlsl, LAYERS_COMPOSE=1) and now, with mcla_gpu_hdr_compose_in_present, takes the
// same sum from the two layers itself. The sum is ONE function (hdr_compose.hlsli, included here as it
// is: its scalar half is plain C++) used by both shaders, and this file is the twin of what is around
// it in each path -- the float16 store and read of the image, the display table's three rules
// (present_ps.hlsl Ramp) and the texel's coordinates with the gap -- so that "the composed result
// equals today's" is checked over every 8-bit blend and a sweep of the float scene:
//   * the two paths give the very same colour wherever the sum is exact in float16 (no UI over the
//     scene, a UI that covers it, the float scene's usual values), and the same to the float16
//     rounding of the image (a half unit in the last place of the sum, carried through the table) for
//     the rest: the partly covered pixels of a UI layer, where the image's rounding of the sum moved
//     the nearest entry of the table by one in the older path;
//   * the sum is finite, never negative and never above 65504 (the table's index), whatever the
//     layers hold (NaN, infinity, negative);
//   * the texels read are the same: the gap clamp of the image path (compose reads at max(position,
//     gap), the present at clamp(at, 0, limit)) and of the layers (clamp(at, gap, limit)) agree at
//     every position, the edges and the neighbours past them included;
//   * the HUD fade (ui_fade.h, the trailer toolkit) goes into the same sum for both paths: at 1 the
//     plain sum to the bit, at 0 the scene alone, in between the compose pass's own expression
//     (ui x fade + scene x (1 - coverage x fade)), and a fading HUD gives the same colour through
//     the image and in the present, to the same float16 rounding as without a fade; a pause view's
//     frame is shown at 1 (ShownUiAlpha). Given the shaders' folder (src/gpu/hlsl) the file also
//     checks that both shaders hand `ui_alpha` to ComposeLayers and that the present's push ends
//     with it (64 bytes, HostPasses::kPushConstantBytes).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <span>
#include <regex>
#include <sstream>
#include <string>

#include "hdr_display_query_rules.h"

// The HLSL intrinsics the scalar half of hdr_compose.hlsli uses.
using uint = std::uint32_t;
inline std::uint32_t asuint(float f) {
  std::uint32_t u;
  std::memcpy(&u, &f, sizeof(u));
  return u;
}
inline float clamp(float x, float lo, float hi) {
  return std::min(std::max(x, lo), hi);
}
#include "hlsl/hdr_compose.hlsli"
#include "ui_fade.h"

namespace {

// The sum without a fade: a fade of 1.
float ComposeCode(float scene, float ui, float coverage) {
  return ::ComposeCode(scene, ui, coverage, 1.0f);
}

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what.c_str());
  }
}

enum class DisplayStatus : long { kSuccess = 0, kAccessDenied = 5, kInsufficientBuffer = 122 };

struct TestDisplayPath {
  int monitor = 0;
  float nits = 0.0f;
};

struct DisplayQueryStep {
  std::uint32_t path_capacity;
  std::uint32_t mode_capacity;
  DisplayStatus query_status;
  std::span<const TestDisplayPath> returned_paths = {};
  DisplayStatus size_status = DisplayStatus::kSuccess;
};

constexpr int kTestMonitor = 9;

void CheckDisplayQuery(const std::string& label, std::initializer_list<DisplayQueryStep> steps,
                       std::size_t expected_queries, std::size_t expected_paths,
                       float expected_nits) {
  using enum DisplayStatus;
  const std::span script(steps.begin(), steps.size());
  std::size_t size_calls = 0;
  std::size_t query_calls = 0;
  const auto paths = mcla::gpu::hdr::QueryActiveDisplayPaths<TestDisplayPath, int>(
      [&](std::uint32_t& path_count, std::uint32_t& mode_count) {
        Check(path_count == 0 && mode_count == 0, label + ": fresh size outputs");
        const auto attempt = size_calls++;
        Check(attempt < script.size(), label + ": expected size call");
        if (attempt >= script.size()) {
          return kAccessDenied;
        }
        const auto& step = script[attempt];
        path_count = step.path_capacity;
        mode_count = step.mode_capacity;
        return step.size_status;
      },
      [&](std::uint32_t& path_count, TestDisplayPath* path_buffer, std::uint32_t& mode_count,
          int* mode_buffer) {
        const auto attempt = query_calls++;
        Check(attempt < expected_queries && attempt < script.size(), label + ": expected query");
        if (attempt >= expected_queries || attempt >= script.size()) {
          return kAccessDenied;
        }
        const auto& step = script[attempt];
        Check(size_calls == query_calls, label + ": each query follows a fresh size call");
        const bool buffers_fit = path_count == step.path_capacity && mode_count == step.mode_capacity &&
                                 path_buffer && mode_buffer;
        Check(buffers_fit, label + ": both buffers use the latest capacities");
        if (!buffers_fit) {
          return kAccessDenied;
        }
        std::printf("display query %s: monitor %d, query %zu, capacities %u/%u, status %ld\n",
                    label.c_str(), kTestMonitor, query_calls, path_count, mode_count,
                    static_cast<long>(step.query_status));
        if (step.query_status == kSuccess) {
          mode_buffer[mode_count - 1] = 1;
          std::copy(step.returned_paths.begin(), step.returned_paths.end(), path_buffer);
          path_count = static_cast<std::uint32_t>(step.returned_paths.size());
        } else {
          // A failed query can leave both the in/out counts and the data unusable.
          path_buffer[0] = {kTestMonitor, 999.0f};
          path_count = 1;
          mode_count = 1;
        }
        return step.query_status;
      },
      kSuccess, kInsufficientBuffer);
  Check(size_calls == script.size(), label + ": expected size-call count");
  Check(query_calls == expected_queries, label + ": expected query count");
  Check(paths.size() == expected_paths, label + ": only returned paths are visible");
  const auto match = std::find_if(paths.begin(), paths.end(), [](const TestDisplayPath& path) {
    return path.monitor == kTestMonitor;
  });
  const float nits = match != paths.end() ? match->nits : 0.0f;
  Check(nits == expected_nits, label + ": requested monitor's SDR white");
  std::printf("display query %s: monitor %d, result %.0f nits\n", label.c_str(), kTestMonitor, nits);
}

void CheckDisplayQueries() {
  using enum DisplayStatus;
  constexpr TestDisplayPath displays[] = {{6, 320.0f}, {kTestMonitor, 200.0f}};
  CheckDisplayQuery("first-call success", {{3, 4, kSuccess, displays}}, 1, 2, 200.0f);
  CheckDisplayQuery("no matching display", {{3, 4, kSuccess, std::span(displays).first(1)}},
                    1, 1, 0.0f);
  CheckDisplayQuery("no active paths returned", {{3, 4, kSuccess}}, 1, 0, 0.0f);
  CheckDisplayQuery("same-size retry", {{2, 4, kInsufficientBuffer}, {2, 4, kSuccess, displays}},
                    2, 2, 200.0f);
  const auto resized = {DisplayQueryStep{1, 2, kInsufficientBuffer},
                        DisplayQueryStep{4, 7, kSuccess, displays}};
  CheckDisplayQuery("resized lists A", resized, 2, 2, 200.0f);
  CheckDisplayQuery("resized lists B", resized, 2, 2, 200.0f);
  CheckDisplayQuery("persistent resize", {{1, 2, kInsufficientBuffer}, {3, 5, kInsufficientBuffer}},
                    2, 0, 0.0f);
  CheckDisplayQuery("other query error", {{3, 4, kAccessDenied}}, 1, 0, 0.0f);
  CheckDisplayQuery("other query error on retry", {{1, 2, kInsufficientBuffer}, {3, 4, kAccessDenied}},
                    2, 0, 0.0f);
  CheckDisplayQuery("size call fails", {{3, 4, kSuccess, {}, kAccessDenied}}, 0, 0, 0.0f);
  CheckDisplayQuery("size call reports insufficient buffer",
                    {{3, 4, kSuccess, {}, kInsufficientBuffer}}, 0, 0, 0.0f);
  CheckDisplayQuery("size call fails on retry",
                    {{1, 2, kInsufficientBuffer}, {3, 4, kSuccess, {}, kAccessDenied}}, 1, 0, 0.0f);
}

// ---- the float16 image the compose pass writes -------------------------------------------------
// The store into R16G16B16A16_FLOAT: round to nearest even, for a value in [0, 65504].
float RoundToHalf(float f) {
  if (f == 0.0f) {
    return 0.0f;
  }
  int e = 0;
  std::frexp(f, &e);                       // f = m x 2^e, m in [0.5, 1): the value's exponent is e - 1
  const int exponent = std::max(e - 1, -14);   // below 2^-14 the half is subnormal: a step of 2^-24
  const double spacing = std::ldexp(1.0, exponent - 10);
  return float(std::nearbyint(double(f) / spacing) * spacing);
}

// ---- the display's table (present_ps.hlsl Ramp) ------------------------------------------------
// 256 entries a channel, 10 bits over 1023, made as the device's table is (monotone, not even steps).
struct Table {
  float v[256][3];
};
Table MakeTable() {
  Table t{};
  const double gamma[3] = {1.0 / 1.09, 1.0 / 1.12, 1.0 / 1.15};
  for (int i = 0; i < 256; ++i) {
    for (int c = 0; c < 3; ++c) {
      t.v[i][c] = float(std::lround(1023.0 * std::pow(i / 255.0, gamma[c]))) / 1023.0f;
    }
  }
  return t;
}
float MaxStep(const Table& t, int c) {
  float m = 0.0f;
  for (int i = 0; i < 255; ++i) {
    m = std::max(m, t.v[i + 1][c] - t.v[i][c]);
  }
  return m;
}

enum class Codes { kPlain, kExtended, kInterpolated };

// present_ps.hlsl Ramp for one channel, the three rules of hdr_flags (none, kExtendedCodes,
// kExtendedCodes | kInterpolatedCodes).
float Ramp(const Table& t, int c, float color, Codes mode) {
  if (mode == Codes::kInterpolated) {
    const float scaled = std::max(color, 0.0f) * 255.0f;
    const std::uint32_t index = std::uint32_t(std::min(std::floor(scaled), 254.0f));
    const float fraction = scaled - float(index);
    const float low = t.v[index][c];
    const float high = t.v[index + 1][c];
    return low + (high - low) * fraction;
  }
  if (mode == Codes::kExtended) {
    const float scaled = std::max(color, 0.0f) * 255.0f;
    float value = t.v[std::uint32_t(std::min(scaled, 255.0f) + 0.5f)][c];
    const float excess = std::max(scaled - 255.0f, 0.0f);
    if (excess > 0.0f) {
      value += (t.v[255][c] - t.v[254][c]) * excess;
    }
    return value;
  }
  return t.v[std::uint32_t(std::min(std::max(color, 0.0f), 1.0f) * 255.0f + 0.5f)][c];
}

// What the display shows for a texel: the older path reads the float16 image of the sum, the new one
// takes the sum from the layers in the same pass.
float Today(const Table& t, int c, float scene, float ui, float coverage, Codes mode,
            float fade = 1.0f) {
  return Ramp(t, c, RoundToHalf(::ComposeCode(scene, ui, coverage, fade)), mode);
}
float Inline(const Table& t, int c, float scene, float ui, float coverage, Codes mode,
             float fade = 1.0f) {
  return Ramp(t, c, ::ComposeCode(scene, ui, coverage, fade), mode);
}

// ---- the sum ----------------------------------------------------------------------------------
void CheckSum() {
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  // The UI over the scene is the game's blend: premultiplied colour plus the scene times what the
  // coverage lets through.
  Check(ComposeCode(0.5f, 0.0f, 0.0f) == 0.5f, "no UI: the scene as it is");
  Check(ComposeCode(0.5f, 0.25f, 1.0f) == 0.25f, "a covering UI: its own colour");
  Check(ComposeCode(0.5f, 0.125f, 0.5f) == 0.375f, "half covered: ui + scene x (1 - coverage)");
  Check(ComposeCode(4.0f, 0.0f, 0.0f) == 4.0f, "the float scene's light above 1 is kept");
  Check(ComposeCode(4.0f, 0.5f, 0.5f) == 2.5f, "... and shows through the UI by what the coverage lets");
  // Whatever the layers hold, the table's index is finite, not negative and at most 65504.
  const float odd[] = {nan, inf, -inf, -1.0f, -1e30f, 1e30f, 65504.0f, 65505.0f, 0.0f, -0.0f};
  bool all_ok = true;
  for (float s : odd) {
    for (float u : odd) {
      for (float a : {0.0f, 0.5f, 1.0f, nan, inf, -1.0f}) {
        const float code = ComposeCode(s, u, a);
        all_ok &= std::isfinite(code) && code >= 0.0f && code <= 65504.0f;
      }
    }
  }
  Check(all_ok, "NaN, infinity and negative inputs give a finite code in [0, 65504]");
  Check(ComposeCode(nan, 0.0f, 0.0f) == 0.0f, "a NaN scene is none");
  Check(ComposeCode(inf, 0.0f, 0.0f) == 65504.0f, "an infinite scene is the float16 maximum");
  Check(ComposeCode(-2.0f, 0.0f, 0.0f) == 0.0f, "a negative sum is zero");
  // The sum of the compose pass and the present's is the same function: the present's expression
  // per channel against the older pass's code written out (one line of frame_layers_ps.hlsl before
  // the shared function), over every 8-bit UI blend.
  bool same = true;
  for (int s = 0; s < 256 && same; s += 5) {
    for (int a = 0; a < 256 && same; ++a) {
      for (int w = 0; w <= a && same; w += 3) {
        const float scene = float(s) / 255.0f, ui = float(w) / 255.0f, cov = float(a) / 255.0f;
        const float code = ui + scene * (1.0f - cov);
        const std::uint32_t bits = asuint(code) & 0x7FFFFFFFu;
        const float old_code = (bits <= 0x7F800000u) ? std::min(std::max(code, 0.0f), 65504.0f) : 0.0f;
        same &= ComposeCode(scene, ui, cov) == old_code;
      }
    }
  }
  Check(same, "the shared sum is the older compose pass's, bit for bit, over the 8-bit blends");
}

// ---- the colour the display gets: today's path against the new one ------------------------------
void CheckColour() {
  const Table table = MakeTable();
  // (1) The 8-bit scene (HDR stage 2's underlay, the menus' frames) under every 8-bit UI blend:
  // nearest entry of the table. The older path's float16 image moved the sum by at most half a unit
  // of the float16 grid (2^-12 of the value, 0.06 of a code near white): equal wherever the sum is
  // exact, and a neighbouring entry where it lands on the rounding point of the table's index.
  for (int c = 0; c < 3; ++c) {
    const float step = MaxStep(table, c);
    long total = 0, differ = 0, exact_total = 0, exact_differ = 0;
    float worst = 0.0f;
    for (int s = 0; s < 256; ++s) {
      for (int a = 0; a < 256; ++a) {
        for (int w = 0; w <= a; ++w) {
          const float scene = float(s) / 255.0f, ui = float(w) / 255.0f, cov = float(a) / 255.0f;
          const float code = ComposeCode(scene, ui, cov);
          const float d = std::fabs(Today(table, c, scene, ui, cov, Codes::kExtended) -
                                    Inline(table, c, scene, ui, cov, Codes::kExtended));
          ++total;
          differ += d != 0.0f;
          worst = std::max(worst, d);
          if (RoundToHalf(code) == code) {  // the sum is exact in float16: nothing for the image to move
            ++exact_total;
            exact_differ += d != 0.0f;
          }
        }
      }
    }
    Check(exact_differ == 0, "8-bit scene, channel " + std::to_string(c) +
                                 ": a sum exact in float16 gives the same colour in both paths (" +
                                 std::to_string(exact_differ) + " of " + std::to_string(exact_total) +
                                 " differ)");
    Check(worst <= step * 1.0001f, "8-bit scene, channel " + std::to_string(c) +
                                       ": the paths differ by at most one step of the table (worst " +
                                       std::to_string(worst * 1023.0f) + " of " +
                                       std::to_string(step * 1023.0f) + " in 10-bit codes)");
    std::printf("  8-bit scene, channel %d: %ld of %ld blends differ (%.2f %%), worst %.1f 10-bit codes\n", c,
                differ, total, 100.0 * double(differ) / double(total), double(worst) * 1023.0);
    // No UI over the scene (coverage 0, nothing drawn): never a difference, the picture of the 3D
    // scene is the same.
    long no_ui_differ = 0;
    for (int s = 0; s < 256; ++s) {
      const float scene = float(s) / 255.0f;
      no_ui_differ += Today(table, c, scene, 0.0f, 0.0f, Codes::kExtended) !=
                      Inline(table, c, scene, 0.0f, 0.0f, Codes::kExtended);
    }
    Check(no_ui_differ == 0, "8-bit scene, channel " + std::to_string(c) + ": no UI, every scene value the same");
  }
  // (2) The float scene (stage 3: float16 values above 1, read between the table's entries): the
  // image's rounding moves the code by at most 2^-11 of it, so the colour by at most that times the
  // table's slope (a step per code) -- and a scene value that is itself a float16, with no UI over
  // it, comes out the same to the bit.
  for (int c = 0; c < 3; ++c) {
    const float step = MaxStep(table, c);
    float worst_ratio = 0.0f;
    long no_ui_differ = 0, total = 0;
    for (int k = 0; k < 6000; ++k) {
      const float scene = RoundToHalf(float(k) * 0.0035f + 0.0001f * float(k % 7));   // 0 .. 21, in float16
      no_ui_differ += Today(table, c, scene, 0.0f, 0.0f, Codes::kInterpolated) !=
                      Inline(table, c, scene, 0.0f, 0.0f, Codes::kInterpolated);
      for (int a = 0; a < 256; a += 17) {
        for (int w = 0; w <= a; w += 13) {
          const float ui = float(w) / 255.0f, cov = float(a) / 255.0f;
          const float code = ComposeCode(scene, ui, cov);
          const float d = std::fabs(Today(table, c, scene, ui, cov, Codes::kInterpolated) -
                                    Inline(table, c, scene, ui, cov, Codes::kInterpolated));
          // the bound: a half unit of the float16 grid at the code, in codes (x255), times the
          // steepest step of the table
          const float bound = (code * 255.0f) * (1.0f / 2048.0f) * step + 1e-6f;
          worst_ratio = std::max(worst_ratio, d / bound);
          ++total;
        }
      }
    }
    Check(no_ui_differ == 0, "float scene, channel " + std::to_string(c) + ": no UI over a float16 scene is the same to the bit");
    Check(worst_ratio <= 1.0f, "float scene, channel " + std::to_string(c) +
                                   ": the paths differ by at most the float16 rounding of the sum through the table (worst " +
                                   std::to_string(worst_ratio) + " of the bound, " + std::to_string(total) + " blends)");
  }
}

// ---- the texels the two paths read --------------------------------------------------------------
void CheckGap() {
  // The compose pass writes pixel (x, y) from the layers' texel at max((x, y), gap); the present
  // reads that image at clamp(at, 0, limit) (a whole image: gap 0). The inline present reads the
  // layers at clamp(at, gap, limit). The same texel for every position, edges and neighbours past
  // them included.
  bool same = true;
  for (int size : {1, 2, 5, 16}) {
    const int limit = size - 1;
    for (int gap = 0; gap <= std::min(2, limit); ++gap) {
      for (int at = -3; at <= size + 2; ++at) {
        const int image_texel = std::min(std::max(at, 0), limit);         // the present's read of the image
        const int via_image = std::max(image_texel, gap);                 // the compose pass's read of the layers
        const int via_layers = std::min(std::max(at, gap), limit);        // the inline present's read
        same &= via_image == via_layers;
      }
    }
  }
  Check(same, "the layers' texel read is the same through the image and in place, gap and edges included");
}

// ---- the HUD fade --------------------------------------------------------------------------------
// The compose pass's own expression from before the sum was one function (frame_layers_ps.hlsl, the
// trailer toolkit's version): the premultiplied layer scaled by the fade, then the finite, [0, 65504] rule.
float ComposePassWithFade(float scene, float ui, float coverage, float fade) {
  const float f = std::min(std::max(fade, 0.0f), 1.0f);
  const float code = ui * f + scene * (1.0f - coverage * f);
  const std::uint32_t bits = asuint(code) & 0x7FFFFFFFu;
  return (bits <= 0x7F800000u) ? std::min(std::max(code, 0.0f), 65504.0f) : 0.0f;
}

constexpr float kFades[] = {0.0f, 0.1f, 0.25f, 0.5f, 0.75f, 0.9f, 1.0f};

void CheckFadeSum() {
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  // The shared sum with a fade is the compose pass's expression, bit for bit, over the 8-bit blends.
  bool pass_same = true, one_same = true, zero_same = true;
  for (int s = 0; s < 256; s += 5) {
    for (int a = 0; a < 256; ++a) {
      for (int w = 0; w <= a; w += 3) {
        const float scene = float(s) / 255.0f, ui = float(w) / 255.0f, cov = float(a) / 255.0f;
        for (float fade : kFades) {
          pass_same &= ::ComposeCode(scene, ui, cov, fade) == ComposePassWithFade(scene, ui, cov, fade);
        }
        // 1: the plain sum of before the fade existed; 0: the scene alone, whatever the UI holds.
        one_same &= ::ComposeCode(scene, ui, cov, 1.0f) ==
                    std::min(std::max(ui + scene * (1.0f - cov), 0.0f), 65504.0f);
        zero_same &= ::ComposeCode(scene, ui, cov, 0.0f) == ::ComposeCode(scene, 0.0f, 0.0f, 1.0f);
      }
    }
  }
  Check(pass_same, "the shared sum with a fade is the compose pass's expression, bit for bit, over the 8-bit blends");
  Check(one_same, "a fade of 1 is the plain sum to the bit");
  Check(zero_same, "a fade of 0 is the scene alone, whatever the UI layer holds");
  // The float scene (above 1) too.
  bool float_zero = true;
  for (int k = 0; k < 6000; k += 7) {
    const float scene = RoundToHalf(float(k) * 0.0035f);
    float_zero &= ::ComposeCode(scene, 0.4f, 0.9f, 0.0f) == scene;
  }
  Check(float_zero, "a fade of 0 keeps the float scene's light above 1 whole");
  // Out of range: clamped, as the shaders' saturate is.
  Check(::ComposeCode(0.2f, 0.5f, 1.0f, 2.0f) == ::ComposeCode(0.2f, 0.5f, 1.0f, 1.0f), "a fade above 1 is 1");
  Check(::ComposeCode(0.2f, 0.5f, 1.0f, -1.0f) == ::ComposeCode(0.2f, 0.5f, 1.0f, 0.0f), "a fade below 0 is 0");
  bool finite = true;
  for (float fade : {nan, inf, -inf, 0.5f}) {
    for (float s : {0.0f, 1.0f, 4.0f, nan, inf}) {
      for (float u : {0.0f, 0.5f, nan, -1.0f}) {
        const float code = ::ComposeCode(s, u, 0.5f, fade);
        finite &= std::isfinite(code) && code >= 0.0f && code <= 65504.0f;
      }
    }
  }
  Check(finite, "whatever the fade holds (NaN, infinity) the code is finite in [0, 65504]");
  // In between it is a straight move from the scene to the game's frame: a covering UI over a scene.
  const float scene = 0.2f, ui = 0.5f;
  Check(std::fabs(::ComposeCode(scene, ui, 1.0f, 0.5f) - 0.35f) < 1e-6f, "half a fade over a covering UI: halfway");
  Check(std::fabs(::ComposeCode(scene, ui, 1.0f, 0.25f) - 0.275f) < 1e-6f, "a quarter of a fade over a covering UI");
  Check(std::fabs(::ComposeCode(scene, ui, 0.5f, 0.5f) - (0.25f + 0.2f * 0.75f)) < 1e-6f,
        "half a fade over a half covering UI: the layer's colour and coverage both halved");
  // The frame of a pause view (the pause menu, the DEBUG menu, the race pause, the map) is shown whole.
  Check(mcla::gpu::ShownUiAlpha(true, 0.3f) == 1.0f, "a pause view's frame is shown at 1 whatever the fade is");
  Check(mcla::gpu::ShownUiAlpha(false, 0.3f) == 0.3f, "a play frame is shown at the fade's alpha");
  Check(::ComposeCode(0.2f, 0.5f, 0.7f, mcla::gpu::ShownUiAlpha(true, 0.0f)) == ::ComposeCode(0.2f, 0.5f, 0.7f, 1.0f),
        "a pause view's sum at a fade of 0 is the game's frame");
}

// A fading HUD looks the same with the compose in the present on and off: the display's colour through
// the float16 image (the older path, with the fade) against the layers summed in place (with the same
// fade), within the float16 rounding as without a fade (CheckColour).
void CheckFadeColour() {
  const Table table = MakeTable();
  for (int c = 0; c < 3; ++c) {
    const float step = MaxStep(table, c);
    for (float fade : kFades) {
      // The 8-bit scene.
      long exact_total = 0, exact_differ = 0;
      float worst = 0.0f;
      for (int s = 0; s < 256; s += 5) {
        for (int a = 0; a < 256; a += 3) {
          for (int w = 0; w <= a; w += 7) {
            const float scene = float(s) / 255.0f, ui = float(w) / 255.0f, cov = float(a) / 255.0f;
            const float code = ::ComposeCode(scene, ui, cov, fade);
            const float d = std::fabs(Today(table, c, scene, ui, cov, Codes::kExtended, fade) -
                                      Inline(table, c, scene, ui, cov, Codes::kExtended, fade));
            worst = std::max(worst, d);
            if (RoundToHalf(code) == code) {
              ++exact_total;
              exact_differ += d != 0.0f;
            }
          }
        }
      }
      const std::string where = "8-bit scene, channel " + std::to_string(c) + ", fade " + std::to_string(fade);
      Check(exact_differ == 0, where + ": a sum exact in float16 gives the same colour in both paths (" +
                                   std::to_string(exact_differ) + " of " + std::to_string(exact_total) + " differ)");
      Check(worst <= step * 1.0001f, where + ": the paths differ by at most one step of the table");
      // The float scene: the float16 rounding of the sum through the table, as without a fade; a
      // fade of 0 leaves the scene alone, which a float16 scene stores exactly, so the paths agree to the bit.
      float worst_ratio = 0.0f;
      long zero_differ = 0;
      for (int k = 0; k < 6000; k += 5) {
        const float fscene = RoundToHalf(float(k) * 0.0035f + 0.0001f * float(k % 7));
        for (int a = 0; a < 256; a += 51) {
          for (int w = 0; w <= a; w += 51) {
            const float ui = float(w) / 255.0f, cov = float(a) / 255.0f;
            const float code = ::ComposeCode(fscene, ui, cov, fade);
            const float d = std::fabs(Today(table, c, fscene, ui, cov, Codes::kInterpolated, fade) -
                                      Inline(table, c, fscene, ui, cov, Codes::kInterpolated, fade));
            const float bound = (code * 255.0f) * (1.0f / 2048.0f) * step + 1e-6f;
            worst_ratio = std::max(worst_ratio, d / bound);
            if (fade == 0.0f) {
              zero_differ += d != 0.0f;
            }
          }
        }
      }
      Check(worst_ratio <= 1.0f, "float scene, channel " + std::to_string(c) + ", fade " + std::to_string(fade) +
                                     ": the paths differ by at most the float16 rounding of the sum through the table (worst " +
                                     std::to_string(worst_ratio) + " of the bound)");
      if (fade == 0.0f) {
        Check(zero_differ == 0, "float scene, channel " + std::to_string(c) +
                                    ", fade 0: the UI is gone and a float16 scene comes out the same to the bit in both paths");
      }
    }
  }
}

// ---- the shaders' text ----------------------------------------------------------------------------
std::string ReadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

// Given src/gpu/hlsl: both shaders that sum the layers hand the fade to ComposeLayers, the shared
// function takes it, and the present's push ends with it (16 four-byte members = 64 bytes, as the C++
// Push in present.h and HostPasses::kPushConstantBytes).
void CheckShaderText(const std::string& dir) {
  const std::string present = ReadFile(dir + "/present_ps.hlsl");
  const std::string layers = ReadFile(dir + "/frame_layers_ps.hlsl");
  const std::string shared = ReadFile(dir + "/hdr_compose.hlsli");
  Check(!present.empty() && !layers.empty() && !shared.empty(), "the three shader files are read from " + dir);
  Check(shared.find("float3 ComposeLayers(float3 scene, float4 ui, float fade)") != std::string::npos,
        "ComposeLayers takes the fade");
  Check(present.find("ComposeLayers(texel, g_textures[BindlessTexture2DIndex(g_push.ui)].Load(where), g_push.ui_alpha)") != std::string::npos,
        "the present hands its push's ui_alpha to ComposeLayers");
  Check(layers.find("ComposeLayers(underlay.rgb, ui, g_push.ui_alpha)") != std::string::npos,
        "the compose pass hands its push's ui_alpha to ComposeLayers");
  const size_t open = present.find("struct PresentPush {");
  const size_t close = open == std::string::npos ? open : present.find("};", open);
  Check(open != std::string::npos && close != std::string::npos, "PresentPush is found");
  if (open != std::string::npos && close != std::string::npos) {
    const std::string body = present.substr(open, close - open);
    const std::regex member(R"((?:^|\n)\s*(uint|float)\s+(\w+)\s*;)");
    std::string last;
    int count = 0;
    for (std::sregex_iterator it(body.begin(), body.end(), member), end; it != end; ++it) {
      ++count;
      last = (*it)[2].str();
    }
    Check(count == 16 && last == "ui_alpha", "PresentPush is 16 four-byte members (64 bytes) and ends with ui_alpha (" +
                                                 std::to_string(count) + " members, last " + last + ")");
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::printf("hdr compose in the present\n");
  CheckDisplayQueries();
  CheckSum();
  CheckColour();
  CheckGap();
  CheckFadeSum();
  CheckFadeColour();
  if (argc > 1) {
    CheckShaderText(argv[1]);
  }
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
