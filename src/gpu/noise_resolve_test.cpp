// Tests of per-frame noise and temporal accumulation without a temporal upscaler (noise_resolve.h).
// This standalone test needs no renderer, ReXGlue or GPU.
//
//   cmake --build <dir> --target larecomp_noise_resolve_test, then run src/gpu/larecomp_noise_resolve_test [<src/gpu dir>] [--print] (about ten seconds).
//
// The shaders' noise functions are compiled as C++ (hlsl_shim.h) and the resolves are C++ twins of the passes (written from the shaders' text; the sources are checked below). For each effect, against a smooth
// truth, with the measures of noise_resolve_check.h:
//   per-frame variation   the number a pixel gets changes at (almost) every pixel every frame, the step is the same for every pixel (nothing slides), no gap over 0.25 in 16 frames
//   the error             rms after the history under a STILL camera and a MOVING one, against what the first fixes left (the fixed blue pattern with the filter alone); the error's lattice (one spatial frequency, a direction);
//                         the flicker (how much the resolved picture changes from frame to frame): the unresolved per-frame noise boils, the resolved one does not
//   the ghost             a shadow edge or a reflection ramp that moves: how far the history trails it
// and the sources: the call sites no longer gate on the upscaler alone, the switch, the flags, the passes and the images.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <iterator>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include "blue_noise_spectrum.h"
#include "car_rt_hit_rules.h"
#include "car_rt_refl_rules.h"
#include "hlsl_shim.h"
#include "noise_resolve.h"
#include "noise_resolve_check.h"
#include "scene_noise.h"

namespace hlsl_shim {
#include "hlsl/blue_noise.hlsli"
#include "hlsl/car_rt_ao_noise.hlsli"
#include "hlsl/shafts_noise.hlsli"
}  // namespace hlsl_shim

namespace nc = noise_check;
namespace hs = hlsl_shim;
namespace nr = mcla::gpu::noise_resolve;
namespace rt = mcla::gpu::car_rt_refl;
namespace hit = mcla::gpu::car_rt_hit;
namespace sn = mcla::gpu::scene_noise;

namespace {

nc::Checks g_check;
constexpr double kPi = 3.14159265358979323846;
constexpr int kN = 64;  // the pictures are kN x kN texels (a power of two for the spectra)

// The AO definitions end at an unindented closing brace. Ignore comments and literals inside
// each definition so they cannot stand in for a guard, call or return.
std::string AoFunction(const std::string& ao, const char* signature) {
  const size_t start = ao.find(signature);
  const size_t end = ao.find("\n}", start);
  if (end == std::string::npos) return {};
  static const std::regex non_code(R"cpp(//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*')cpp");
  static const std::regex whitespace(R"(\s+)");
  return std::regex_replace(std::regex_replace(ao.substr(start, end - start), non_code, " "), whitespace, " ");
}

size_t Matches(const std::string& text, const std::regex& pattern) {
  return size_t(std::distance(std::sregex_iterator(text.begin(), text.end(), pattern), std::sregex_iterator()));
}

// ---------------------------------------------------------------------------
// the images
// ---------------------------------------------------------------------------

struct Image {
  std::vector<float> v;
  bool periodic = true;
  Image() : v(size_t(kN) * size_t(kN), 0.0f) {}
  int Wrap(int i) const { return periodic ? ((i % kN) + kN) % kN : std::clamp(i, 0, kN - 1); }
  float& At(int x, int y) { return v[size_t(Wrap(y)) * size_t(kN) + size_t(Wrap(x))]; }
  float At(int x, int y) const { return v[size_t(Wrap(y)) * size_t(kN) + size_t(Wrap(x))]; }
  // bilinear read at a texel-centre position (x, y in texels, the centre of texel i is i)
  float Sample(double x, double y) const {
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const double fx = x - x0, fy = y - y0;
    return float((1 - fx) * (1 - fy) * At(x0, y0) + fx * (1 - fy) * At(x0 + 1, y0) + (1 - fx) * fy * At(x0, y0 + 1) + fx * fy * At(x0 + 1, y0 + 1));
  }
};

double Rms(const Image& a, const std::function<double(int, int)>& truth, double* mean_out = nullptr) {
  double sum = 0.0, sum2 = 0.0;
  for (int y = 0; y < kN; ++y) {
    for (int x = 0; x < kN; ++x) {
      const double e = double(a.At(x, y)) - truth(x, y);
      sum += e;
      sum2 += e * e;
    }
  }
  const double n = double(kN) * double(kN);
  if (mean_out) {
    *mean_out = sum / n;
  }
  return std::sqrt(sum2 / n);
}

// the error image with its mean taken out, as the spectra want it
blue_noise_spectrum::Shape ShapeOf(const Image& a, const std::function<double(int, int)>& truth) {
  std::vector<double> e(size_t(kN) * size_t(kN));
  for (int y = 0; y < kN; ++y) {
    for (int x = 0; x < kN; ++x) {
      e[size_t(y) * kN + size_t(x)] = double(a.At(x, y)) - truth(x, y);
    }
  }
  return blue_noise_spectrum::Analyse(blue_noise_spectrum::Power(e, kN, true), kN);
}

double Flicker(const Image& a, const Image& b) {
  double s = 0.0;
  for (size_t i = 0; i < a.v.size(); ++i) {
    const double d = double(a.v[i]) - double(b.v[i]);
    s += d * d;
  }
  return std::sqrt(s / double(a.v.size()));
}

// ---------------------------------------------------------------------------
// the contact image's resolve: the occlusion's filter (hlsl/ao_common.hlsli AoBilateralEdge) and temporal pass (hlsl/ao_temporal_ps.hlsl, the plain variant) over a plane
// ---------------------------------------------------------------------------

// The filter's 3 x 3 on a plane (no depth weight to speak of): the spatial weights (sigma 0.9) times the visibility's difference weight (sigma 0.2). The vehicle march's marks are not modelled (the filter
// takes them out before the history: ao.cpp RecordContactHistory runs over its plain result).
Image Filter(const Image& raw) {
  Image out;
  for (int y = 0; y < kN; ++y) {
    for (int x = 0; x < kN; ++x) {
      const double c = raw.At(x, y);
      double sum = c, weights = 1.0;
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          if (dx == 0 && dy == 0) {
            continue;
          }
          const double q = raw.At(x + dx, y + dy);
          const double w = std::exp(-0.5 * double(dx * dx + dy * dy) / (0.9 * 0.9)) * std::exp(-0.5 * (q - c) * (q - c) / (0.2 * 0.2));
          sum += q * w;
          weights += w;
        }
      }
      out.At(x, y) = float(sum / weights);
    }
  }
  return out;
}

// The temporal pass: the history read at (x + sx, y + sy) (the reprojection of a plane under a camera that moved by (sx, sy) texels: exact), clamped to the 3 x 3 range of this frame's filtered value plus kClampMargin
// (0.08), blended at `weight` (1 - 1 / min(age + 2, cap)). A pixel with no history (weight 0) takes the frame's own value (the contact image's flag mode: no wide blur).
constexpr float kAoClampMargin = 0.08f;
Image Accumulate(const Image& current, const Image* history, double weight, double sx, double sy, float margin = kAoClampMargin) {
  Image out;
  for (int y = 0; y < kN; ++y) {
    for (int x = 0; x < kN; ++x) {
      const float c = current.At(x, y);
      if (!history || weight <= 0.0) {
        out.At(x, y) = c;
        continue;
      }
      float lo = c, hi = c;
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          lo = std::min(lo, current.At(x + dx, y + dy));
          hi = std::max(hi, current.At(x + dx, y + dy));
        }
      }
      const float h = std::clamp(history->Sample(double(x) + sx, double(y) + sy), lo - margin, hi + margin);
      out.At(x, y) = float(std::clamp(double(c) + (double(h) - double(c)) * weight, 0.0, 1.0));
    }
  }
  return out;
}

// What the contact march and the traced sun ray make of their noise at a pixel and frame: a visibility 0 or 1.
using Visibility = std::function<float(int x, int y, uint32_t frame_term, double world_x, double world_y)>;

struct Run {
  Image last;
  Image before_last;
};

// What a noisy run leaves over the same pipeline fed the noise-free expectation: the NOISE residual (the pipeline's own bias, the filter's blur, the history's bilinear read, is in both and cancels), its mean
// taken out, its flicker (how much it changes from the frame before) and, for the periodic pictures, where its energy sits in the spectrum.
struct Metrics {
  double rms = 0.0;
  double flicker = 0.0;
  blue_noise_spectrum::Shape shape;
};

Metrics Compare(const Run& noisy, const Run& clean, bool spectrum) {
  Metrics m;
  std::vector<double> now(noisy.last.v.size()), before(noisy.last.v.size());
  double mean = 0.0;
  for (size_t i = 0; i < now.size(); ++i) {
    now[i] = double(noisy.last.v[i]) - double(clean.last.v[i]);
    before[i] = double(noisy.before_last.v[i]) - double(clean.before_last.v[i]);
    mean += now[i];
  }
  mean /= double(now.size());
  double s2 = 0.0, f2 = 0.0;
  for (size_t i = 0; i < now.size(); ++i) {
    s2 += (now[i] - mean) * (now[i] - mean);
    f2 += (now[i] - before[i]) * (now[i] - before[i]);
  }
  m.rms = std::sqrt(s2 / double(now.size()));
  m.flicker = std::sqrt(f2 / double(now.size()));
  if (spectrum) {
    m.shape = blue_noise_spectrum::Analyse(blue_noise_spectrum::Power(now, kN, true), kN);
  }
  return m;
}

// Frames of the pass: the noise (`vary`: the frame term moves every frame; else frame 0), the filter, and with `history` the temporal pass. `noise_free` feeds the pipeline the expectation instead (the reference
// of Compare). The world's true visibility field shifts with the camera by (sx, sy) texels a frame (the world position of a texel at frame f is (x + sx f, y + sy f)).
Run RunContact(const Visibility& visibility, const std::function<double(double, double)>& truth, bool vary, bool history, bool noise_free, int frames, double sx, double sy, int cap = 12) {
  Run run;
  Image prev;
  bool have = false;
  int age = 0;
  for (int f = 0; f < frames; ++f) {
    Image raw;
    for (int y = 0; y < kN; ++y) {
      for (int x = 0; x < kN; ++x) {
        const double wx = double(x) + sx * double(f), wy = double(y) + sy * double(f);
        raw.At(x, y) = noise_free ? float(truth(wx, wy)) : visibility(x, y, vary ? uint32_t(100 + f) & 1023u : 0u, wx, wy);
      }
    }
    Image filtered = Filter(raw);
    Image result = filtered;
    if (history) {
      const double weight = have ? 1.0 - 1.0 / double(std::min(age + 2, cap)) : 0.0;
      result = Accumulate(filtered, have ? &prev : nullptr, weight, sx, sy);
      age = have ? std::min(age + 1, cap) : 0;
    }
    run.before_last = run.last;
    run.last = result;
    prev = result;
    have = true;
  }
  return run;
}

// The contact march: the ray's start is the noise inside its first step, a thin occluder of coverage c (the share of a step it covers) hits when the noise falls in its interval: visibility 1 where the noise
// is at or above c. The noise is the shader's: the blue tile (channel 0) plus the frame term times 0.75487766624669 (ao_contact_ps.hlsl).
bool g_uniform = false;  // the spectra want a stationary noise: a field with the same coverage everywhere (a smooth field modulates the noise's variance by p (1 - p), which shows as one frequency)
double Coverage(double wx, double wy) { return g_uniform ? 0.5 : 0.5 + 0.4 * std::sin(2.0 * kPi * (2.0 * wx + 1.0 * wy) / double(kN)); }
double MarchTruth(double wx, double wy) { return 1.0 - Coverage(wx, wy); }
float MarchVisibility(int x, int y, uint32_t frame_term, double wx, double wy) {
  const float noise = hs::frac(hs::BlueNoiseTileAt(x, y, 0u) + float(frame_term) * 0.75487766624669f);
  return noise >= float(Coverage(wx, wy)) ? 1.0f : 0.0f;
}
// The same with the occluder's soft edge (the step's ramp covers a quarter of a step: a thicker occluder, the common case of the world's pixels): a ramp, not a binary stipple. The truth is the ramp's mean over the noise.
double SoftTruth(double wx, double wy) {
  const double c = Coverage(wx, wy);
  double sum = 0.0;
  for (int i = 0; i < 256; ++i) {
    const double n = (double(i) + 0.5) / 256.0;
    sum += std::clamp((n - c) / 0.25 + 0.5, 0.0, 1.0);
  }
  return sum / 256.0;
}
float SoftVisibility(int x, int y, uint32_t frame_term, double wx, double wy) {
  const float noise = hs::frac(hs::BlueNoiseTileAt(x, y, 0u) + float(frame_term) * 0.75487766624669f);
  return std::clamp((noise - float(Coverage(wx, wy))) / 0.25f + 0.5f, 0.0f, 1.0f);
}

// The traced sun ray: the disc sample (radius sqrt(u1), angle 2 pi u2: two numbers of car_rt_ao_noise.hlsli) against an edge at offset d across the sun's disc: lit where the sample's offset along the edge's
// normal is at or beyond d. The truth is the share of the disc beyond d.
double SunOffset(double wx, double wy) { return g_uniform ? 0.0 : 1.1 * std::sin(2.0 * kPi * (1.0 * wx + 2.0 * wy) / double(kN)); }
double SunTruth(double wx, double wy) {
  static std::vector<double> table;  // 1 - P(offset < d), d from -1.2 to 1.2 in 241 steps
  if (table.empty()) {
    for (int i = 0; i <= 240; ++i) {
      const double d = -1.2 + 2.4 * double(i) / 240.0;
      int lit = 0, total = 0;
      for (int a = 0; a < 200; ++a) {
        for (int b = 0; b < 200; ++b) {
          const double u1 = (double(a) + 0.5) / 200.0, u2 = (double(b) + 0.5) / 200.0;
          lit += std::sqrt(u1) * std::cos(2.0 * kPi * u2) >= d ? 1 : 0;
          ++total;
        }
      }
      table.push_back(double(lit) / double(total));
    }
  }
  const double d = std::clamp(SunOffset(wx, wy), -1.2, 1.2);
  const double f = (d + 1.2) / 2.4 * 240.0;
  const int i = std::min(int(f), 239);
  return table[size_t(i)] + (table[size_t(i) + 1] - table[size_t(i)]) * (f - double(i));
}
float SunVisibility(int x, int y, uint32_t frame_term, double wx, double wy) {
  const hs::float2 u = hs::CarRtSunNoise(x, y, true, frame_term);
  return std::sqrt(u.x) * std::cos(2.0f * float(kPi) * u.y) >= float(SunOffset(wx, wy)) ? 1.0f : 0.0f;
}

void TestVariation() {
  const auto march = [](int x, int y, uint32_t f) {
    return std::pair<float, float>(hs::frac(hs::BlueNoiseTileAt(x, y, 0u) + float((100u + f) & 1023u) * 0.75487766624669f), 0.0f);
  };
  const nc::PerFrame p = nc::PerFrameOf(march, 0);
  if (g_check.print) {
    nc::Print("contact march ray start, by frame", p);
  }
  // (the march's frame term is a float multiple, not the wrapped 32 bit fraction of the other effects: the step is the same for every pixel all the same, and the numbers stay uniform)
  g_check(p.changed > 0.99 && p.step_spread < 1e-3 && std::fabs(p.mean - 0.5) < 0.01 && std::fabs(p.var - 1.0 / 12.0) < 0.004,
          nc::Num("the contact march's start changes at every pixel every frame (%.3f), is uniform (mean %.3f, variance %.4f) and takes the same step at every pixel (%.6f): nothing slides", p.changed, p.mean, p.var, p.step_spread));
  const auto sun = [](int x, int y, uint32_t f) {
    const hs::float2 u = hs::CarRtSunNoise(x, y, true, (100u + f) & 1023u);
    return std::pair<float, float>(u.x, u.y);
  };
  for (int channel = 0; channel < 2; ++channel) {
    const nc::PerFrame q = nc::PerFrameOf(sun, channel);
    g_check(q.changed > 0.99 && q.max_gap < 0.25 && q.step_spread < 1e-4 && std::fabs(q.mean - 0.5) < 0.01,
            nc::Num("the traced sun ray's number %d changes at every pixel every frame (%.3f), leaves no gap over %.3f in 16 frames and takes one step at every pixel (%.6f)", channel + 1, q.changed, q.max_gap, q.step_spread));
  }
  // the fixed pattern the first fixes kept (frame term 0) really is one pattern
  bool fixed = true;
  for (int y = 0; y < 16 && fixed; ++y) {
    for (int x = 0; x < 16 && fixed; ++x) {
      fixed = MarchVisibility(x, y, 0u, x, y) == MarchVisibility(x, y, 0u, x, y) && SunVisibility(x, y, 0u, 0.0, 0.0) == SunVisibility(x, y, 0u, 0.0, 0.0);
    }
  }
  g_check(fixed, "(the fixed pattern is the frame term 0: the A/B switch's old behaviour)");
}

void TestContact(const char* what, const Visibility& vis, const std::function<double(double, double)>& truth) {
  // still camera
  const Run clean_fixed = RunContact(vis, truth, false, false, true, 14, 0, 0);
  const Run clean_resolved = RunContact(vis, truth, true, true, true, 14, 0, 0);
  const Metrics fixed = Compare(RunContact(vis, truth, false, false, false, 14, 0, 0), clean_fixed, true);
  const Metrics vary_only = Compare(RunContact(vis, truth, true, false, false, 14, 0, 0), clean_fixed, true);
  const Metrics resolved = Compare(RunContact(vis, truth, true, true, false, 14, 0, 0), clean_resolved, false);
  g_uniform = true;
  const Metrics uniform = Compare(RunContact(vis, truth, true, true, false, 14, 0, 0), RunContact(vis, truth, true, true, true, 14, 0, 0), true);
  g_uniform = false;
  if (g_check.print) {
    std::printf("  %s, still: fixed pattern + filter: noise rms %.4f flicker %.4f | per-frame noise + filter only: rms %.4f flicker %.4f | + history: rms %.4f flicker %.4f, one frequency %.4f, direction %.2f (a uniform field)\n", what,
                fixed.rms, fixed.flicker, vary_only.rms, vary_only.flicker, resolved.rms, resolved.flicker, uniform.shape.peak_share, uniform.shape.wedge_ratio);
  }
  g_check(resolved.rms < 0.45 * fixed.rms,
          nc::Num("%s, still camera: after 14 frames the history leaves a noise rms of %.4f against the fixed pattern's %.4f (%.2f of it)", what, resolved.rms, fixed.rms, resolved.rms / fixed.rms));
  g_check(vary_only.flicker > 5.0 * resolved.flicker && fixed.flicker < 1e-6,
          nc::Num("%s: a per-frame noise nothing averages boils (flicker %.4f a frame); the history takes it to %.4f; the fixed pattern has none (%.4f)", what, vary_only.flicker, resolved.flicker, fixed.flicker));
  g_check(uniform.shape.peak_share < 0.012 && uniform.shape.wedge_ratio < 3.0,
          nc::Num("%s: the resolved noise of a uniform field has no lattice (%.4f of it in one frequency, a direction %.2f times the mean)", what, uniform.shape.peak_share, uniform.shape.wedge_ratio));
  // moving camera: the world's field moves by (0.5, 0.25) texels a frame, the history is read at the reprojected place (a plane: exact, the bilinear read blurs a little: the same in the reference)
  const Run clean_moving_fixed = RunContact(vis, truth, false, false, true, 14, 0.5, 0.25);
  const Run clean_moving = RunContact(vis, truth, true, true, true, 14, 0.5, 0.25);
  const Metrics moving_fixed = Compare(RunContact(vis, truth, false, false, false, 14, 0.5, 0.25), clean_moving_fixed, false);
  const Metrics moving = Compare(RunContact(vis, truth, true, true, false, 14, 0.5, 0.25), clean_moving, false);
  if (g_check.print) {
    std::printf("  %s, moving 0.5, 0.25 texels a frame: fixed noise rms %.4f | resolved rms %.4f flicker %.4f\n", what, moving_fixed.rms, moving.rms, moving.flicker);
  }
  g_check(moving.rms < 0.7 * moving_fixed.rms,
          nc::Num("%s, moving camera: the history's noise rms %.4f against the fixed pattern's %.4f (%.2f of it): the bilinear read of a moving history costs some of the gain, not all (the residual is carried with the world, as the occlusion's)",
                  what, moving.rms, moving_fixed.rms, moving.rms / moving_fixed.rms));
}

// A shadow edge that moves while the camera stands still (a car driving by, the sun's own move): the same clamp and weights as the occlusion's, so the same ghost.
void TestContactGhost() {
  const auto edge_visibility = [](int x, int, uint32_t, double, double) { return 0.0f * float(x); };  // unused: the edge image is made below
  (void)edge_visibility;
  Image prev;
  bool have = false;
  int age = 0;
  double worst_far = 0.0, worst_near = 0.0;
  for (int f = 0; f < 16; ++f) {
    Image raw;
    raw.periodic = false;
    const int edge = 20 + f;  // pixels left of the edge are in shadow
    for (int y = 0; y < kN; ++y) {
      for (int x = 0; x < kN; ++x) {
        raw.At(x, y) = x < edge ? 0.0f : 1.0f;
      }
    }
    Image filtered = Filter(raw);
    filtered.periodic = false;
    const double weight = have ? 1.0 - 1.0 / double(std::min(age + 2, 12)) : 0.0;
    Image result = Accumulate(filtered, have ? &prev : nullptr, weight, 0.0, 0.0);
    result.periodic = false;
    if (have) {
      for (int x = 0; x < kN; ++x) {
        const double ghost = std::fabs(double(result.At(x, 32)) - double(filtered.At(x, 32)));
        const int distance = std::abs(x - edge);
        (distance >= 3 ? worst_far : worst_near) = std::max(distance >= 3 ? worst_far : worst_near, ghost);
      }
    }
    prev = result;
    have = true;
    age = std::min(age + 1, 12);
  }
  if (g_check.print) {
    std::printf("  moving shadow edge (1 texel a frame, camera still): the history differs from the frame's own value by at most %.3f at 3 texels or more from the edge and %.3f within 2\n", worst_far, worst_near);
  }
  g_check(worst_far <= (1.0 - 1.0 / 12.0) * double(kAoClampMargin) + 0.01,
          nc::Num("a shadow edge that moves at a texel a frame leaves a ghost of at most %.3f beyond 2 texels of the edge: the clamp's margin %.2f times the weight %.3f (the occlusion's history leaves the same: one pass, one clamp)",
                  worst_far, double(kAoClampMargin), 1.0 - 1.0 / 12.0));
}

// ---------------------------------------------------------------------------
// When the contact history is planned (noise_resolve.h ContactHistoryRuns), these are the three cases.
// ---------------------------------------------------------------------------

// What one frame of the contact image is told: whether the history is wanted (Plan::contact_history before Run's decision), whether its pass can be recorded (its pipeline is made), and whether the pass starts over
// (the first frame, a gap, a cut, a view switch or a new size: ChooseContactHistory turns the history off for that frame, the pass still runs).
struct FramePlan {
  bool planned = true;
  bool pass_made = true;
  bool reset = false;
};

// RunContact with the plan of each frame: the noise moves only on a frame whose pass runs (nr::FrameTerm, as ao.cpp does), the pass starts from the frame as it is after a frame that did not run (the images are
// kept or made again, their old content is never read: ChooseContactHistory). `each` takes every frame's result.
Run RunContactPlanned(const Visibility& vis, const std::function<double(double, double)>& truth, bool noise_free, int frames, const std::function<FramePlan(int)>& plan_of, std::vector<Image>* each = nullptr) {
  Run run;
  Image prev;
  bool have = false;
  int age = 0;
  for (int f = 0; f < frames; ++f) {
    const FramePlan p = plan_of(f);
    const bool runs = nr::ContactHistoryRuns(p.planned, p.pass_made);
    Image raw;
    for (int y = 0; y < kN; ++y) {
      for (int x = 0; x < kN; ++x) {
        raw.At(x, y) = noise_free ? float(truth(double(x), double(y))) : vis(x, y, nr::FrameTerm(false, runs, uint64_t(100 + f), 1023u), double(x), double(y));
      }
    }
    const Image filtered = Filter(raw);
    Image result = filtered;
    if (runs) {
      const bool use = have && !p.reset;
      result = Accumulate(filtered, use ? &prev : nullptr, use ? 1.0 - 1.0 / double(std::min(age + 2, 12)) : 0.0, 0.0, 0.0);
      age = use ? std::min(age + 1, 12) : 0;
      have = true;
    } else {
      have = false;  // no pass this frame: the next one starts from its own frame
    }
    run.before_last = run.last;
    run.last = result;
    prev = result;
    if (each) {
      each->push_back(result);
    }
  }
  return run;
}

void TestContactHistoryPlan() {
  g_check(nr::ContactHistoryRuns(true, true) && !nr::ContactHistoryRuns(true, false) && !nr::ContactHistoryRuns(false, true) && !nr::ContactHistoryRuns(false, false),
          "ContactHistoryRuns: the history runs when it is planned and its pass is made, and for no other reason (the stencil plane is not an input)");
  g_check(nr::FrameTerm(false, nr::ContactHistoryRuns(true, true), 77, 1023) == 77u && nr::FrameTerm(false, nr::ContactHistoryRuns(true, false), 77, 1023) == 0u &&
              nr::FrameTerm(false, nr::ContactHistoryRuns(false, true), 77, 1023) == 0u,
          "the noise moves on a frame exactly when the history's pass runs (no upscaler): a frame whose pass cannot be recorded holds its noise, none moves it for nothing");
  const Visibility& vis = SoftVisibility;
  const auto& truth = SoftTruth;
  const int frames = 14;
  const auto always = [](bool planned) { return [planned](int) { return FramePlan{planned, true, false}; }; };
  const Run clean_fixed = RunContactPlanned(vis, truth, true, frames, always(false));
  const Run clean_resolved = RunContactPlanned(vis, truth, true, frames, always(true));
  // 1. NO STENCIL PLANE AT ALL, every frame. The active history pass reads no vehicle (AoVehicleId is 0). Compare it with the fixed pattern that clearing the history plan would leave. The frozen pattern is
  // the stale picture the owner does not want, the moving noise with no pass would be the grain: only the pass leaves less error than the one and less boil than the other.
  const Metrics frozen = Compare(RunContactPlanned(vis, truth, false, frames, always(false)), clean_fixed, false);
  const Metrics resolved = Compare(RunContactPlanned(vis, truth, false, frames, always(true)), clean_resolved, false);
  const Metrics grain = Compare(RunContact(vis, truth, true, false, false, frames, 0, 0), RunContact(vis, truth, false, false, true, frames, 0, 0), false);
  if (g_check.print) {
    std::printf("  contact history without a stencil plane: frozen pattern (F6) rms %.4f flicker %.4f | grain (moving noise, no pass) rms %.4f flicker %.4f | the pass runs: rms %.4f flicker %.4f\n", frozen.rms, frozen.flicker,
                grain.rms, grain.flicker, resolved.rms, resolved.flicker);
  }
  g_check(resolved.rms < 0.45 * frozen.rms && resolved.flicker < 0.2 * grain.flicker && frozen.flicker < 1e-6,
          nc::Num("no stencil plane: the pass that runs leaves a noise rms of %.4f against the frozen pattern's %.4f and a flicker of %.4f against the unaveraged noise's %.4f", resolved.rms, frozen.rms, resolved.flicker, grain.flicker));
  // 2. A SKIPPED FRAME: the pass cannot be recorded at frame 6 (its pipeline is not made). That frame is the fixed pattern, exactly (no boil of a moving noise nothing averages); the frames after start over from
  // their own and recover.
  std::vector<Image> skipped_frames, fixed_frames;
  const Run skipped = RunContactPlanned(vis, truth, false, frames, [](int f) { return FramePlan{true, f != 6, false}; }, &skipped_frames);
  RunContactPlanned(vis, truth, false, frames, always(false), &fixed_frames);
  const Run clean_skipped = RunContactPlanned(vis, truth, true, frames, [](int f) { return FramePlan{true, f != 6, false}; });
  const Metrics after_skip = Compare(skipped, clean_skipped, false);
  g_check(skipped_frames[6].v == fixed_frames[6].v,
          "a frame whose pass cannot be recorded is the fixed pattern through the filter, frame for frame: its noise held");
  g_check(after_skip.rms < 0.7 * frozen.rms && after_skip.flicker < 0.4 * grain.flicker,
          nc::Num("the frames after a skipped frame recover: noise rms %.4f against the frozen pattern's %.4f, flicker %.4f against the unaveraged noise's %.4f (the history starts over from the frame as it is)", after_skip.rms, frozen.rms,
                  after_skip.flicker, grain.flicker));
  // 3. A SIZE CHANGE (or a gap, a cut, a view switch): at frame 6 the pass runs with its history off. The noise moves on that frame (the pass averages it from the next on), and the old history is not read.
  std::vector<Image> resized_frames;
  const auto restart_at_6 = [](int f) { return FramePlan{true, true, f == 6}; };
  const Run resized = RunContactPlanned(vis, truth, false, frames, restart_at_6, &resized_frames);
  const Metrics after_resize = Compare(resized, RunContactPlanned(vis, truth, true, frames, restart_at_6), false);
  Image moving_noise;  // the frame's own noise through the filter, with nothing before it
  for (int y = 0; y < kN; ++y) {
    for (int x = 0; x < kN; ++x) {
      moving_noise.At(x, y) = vis(x, y, nr::FrameTerm(false, true, uint64_t(100 + 6), 1023u), double(x), double(y));
    }
  }
  g_check(resized_frames[6].v != fixed_frames[6].v && resized_frames[6].v == Filter(moving_noise).v,
          "a frame whose history starts over (a new size, a gap, a cut) takes its moving noise through the filter alone: the old history's content is not read");
  g_check(after_resize.rms < 0.7 * frozen.rms && after_resize.flicker < 0.4 * grain.flicker,
          nc::Num("the frames after a restart of the history recover: noise rms %.4f against the frozen pattern's %.4f, flicker %.4f against the unaveraged noise's %.4f", after_resize.rms, frozen.rms, after_resize.flicker, grain.flicker));
}

// ---------------------------------------------------------------------------
// the shafts: the radial blur's start noise, averaged with the last frame's image shifted by the sun's own move
// ---------------------------------------------------------------------------

constexpr int kShaftSteps = 32;
double Shine(double u, double v, double parallax_u) {  // the sky's brightness: sky above a skyline (smooth edge, as the bilinear read of the half size image)
  const double h = 0.52 + 0.1 * std::sin(2.0 * kPi * (2.0 * (u + parallax_u))) + 0.05 * std::sin(2.0 * kPi * (5.0 * (u + parallax_u) + 0.3));
  const double t = std::clamp((h - v) / 0.04 + 0.5, 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

// One frame of the blur: the sun at `sun`, the scene shifted by `scene` (u) and `parallax` (the layer that moves faster than the sun: trees beside the road); `expected` averages the start noise out.
float Blur(int x, int y, double sun_u, double sun_v, double scene, double parallax, uint32_t shift, bool expected) {
  const double u = (double(x) + 0.5) / kN, v = (double(y) + 0.5) / kN;
  const double du = (sun_u - u) * 0.9 / kShaftSteps, dv = (sun_v - v) * 0.9 / kShaftSteps;
  const int variants = expected ? 64 : 1;
  double total = 0.0;
  for (int k = 0; k < variants; ++k) {
    const double noise = expected ? (double(k) + 0.5) / 64.0 : double(hs::ShaftsStartNoise(x, y, hs::float2(float(x) + 0.5f, float(y) + 0.5f), true, shift));
    double sum = 0.0;
    for (int i = 0; i < kShaftSteps; ++i) {
      sum += Shine(u + du * (noise + double(i) + 1.0) + scene, v + dv * (noise + double(i) + 1.0), parallax);
    }
    total += sum / kShaftSteps;
  }
  return float(total / variants);
}

Run RunShafts(bool vary, bool history, bool noise_free, int frames, double turn_u, double parallax_rate, bool guards = true) {
  Run run;
  Image prev;
  bool have = false;
  uint32_t held = 0;
  double sun_u = 0.5, sun_v = 0.18, prev_sun_u = 0.5, prev_sun_v = 0.18;
  for (int f = 0; f < frames; ++f) {
    sun_u = 0.5 - turn_u * f;  // the camera turns: the scene and the sun move left together
    Image current;
    current.periodic = false;
    for (int y = 0; y < kN; ++y) {
      for (int x = 0; x < kN; ++x) {
        current.At(x, y) = Blur(x, y, sun_u, sun_v, turn_u * f, parallax_rate * f, vary ? uint32_t(100 + f) & 1023u : 0u, noise_free);
      }
    }
    Image result = current;
    if (history && have) {
      // the history is read at the texel's place shifted by the sun's move (last sun - this sun), as the shader does; the weight, the clamp and the margin are noise_resolve.h's
      const double shift_u = (prev_sun_u - sun_u), shift_v = (prev_sun_v - sun_v);
      const bool keep = nr::ShaftsKeepsHistory(float(shift_u), float(shift_v), 1.0f);
      const double weight = keep ? double(nr::ShaftsHistoryWeight(held)) : 0.0;
      for (int y = 0; y < kN; ++y) {
        for (int x = 0; x < kN; ++x) {
          float lo = current.At(x, y), hi = lo;
          for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
              lo = std::min(lo, current.At(x + dx, y + dy));
              hi = std::max(hi, current.At(x + dx, y + dy));
            }
          }
          const double hx = double(x) + shift_u * kN, hy = double(y) + shift_v * kN;
          const bool inside = hx >= -0.5 && hx <= kN - 0.5 && hy >= -0.5 && hy <= kN - 0.5;
          if (keep && inside) {
            const float raw = prev.Sample(hx, hy);
            const float h = guards ? std::clamp(raw, lo - nr::kShaftsClampMargin, hi + nr::kShaftsClampMargin) : raw;
            const double kept = weight * (guards ? double(nr::StaleKeep(std::fabs(raw - current.At(x, y)), nr::kShaftsStaleFrom, nr::kShaftsStaleTo)) : 1.0);  // the shader's stale rule
            result.At(x, y) = float(double(current.At(x, y)) + (double(h) - double(current.At(x, y))) * kept);
          }
        }
      }
      held = keep ? std::min(held + 1u, 64u) : 0u;
    } else if (history) {
      held = 0;
    }
    run.before_last = run.last;
    run.last = result;
    prev = result;
    prev.periodic = false;
    have = true;
    prev_sun_u = sun_u;
    prev_sun_v = sun_v;
  }
  return run;
}

// The largest difference of two runs' last pictures away from the border.
double Worst(const Run& a, const Run& b) {
  double worst = 0.0;
  for (int y = 2; y < kN - 2; ++y) {
    for (int x = 2; x < kN - 2; ++x) {
      worst = std::max(worst, std::fabs(double(a.last.At(x, y)) - double(b.last.At(x, y))));
    }
  }
  return worst;
}

void TestShafts() {
  const auto start = [](int x, int y, uint32_t f) { return std::pair<float, float>(hs::ShaftsStartNoise(x, y, hs::float2(float(x) + 0.5f, float(y) + 0.5f), true, (100u + f) & 1023u), 0.0f); };
  const nc::PerFrame p = nc::PerFrameOf(start, 0);
  g_check(p.changed > 0.99 && p.max_gap < 0.25 && p.step_spread < 1e-4 && std::fabs(p.mean - 0.5) < 0.01,
          nc::Num("the shafts' ray start changes at every texel every frame (%.3f), leaves no gap over %.3f in 16 frames and takes one step at every texel (%.6f)", p.changed, p.max_gap, p.step_spread));
  // still camera (the sun and the scene stand still)
  const Run clean_fixed = RunShafts(false, false, true, 14, 0.0, 0.0);
  const Run clean_resolved = RunShafts(true, true, true, 14, 0.0, 0.0);
  const Metrics fixed = Compare(RunShafts(false, false, false, 14, 0.0, 0.0), clean_fixed, false);
  const Metrics vary_only = Compare(RunShafts(true, false, false, 14, 0.0, 0.0), clean_fixed, false);
  const Metrics resolved = Compare(RunShafts(true, true, false, 14, 0.0, 0.0), clean_resolved, false);
  if (g_check.print) {
    std::printf("  shafts, still: fixed noise rms %.5f flicker %.5f | per-frame only rms %.5f flicker %.5f | + history rms %.5f flicker %.5f\n", fixed.rms, fixed.flicker, vary_only.rms, vary_only.flicker, resolved.rms,
                resolved.flicker);
  }
  g_check(resolved.rms < 0.65 * fixed.rms && resolved.rms < 0.65 * vary_only.rms,
          nc::Num("shafts, still camera: after 14 frames the history leaves a noise rms of %.5f against the fixed pattern's %.5f and one frame's per-frame noise %.5f", resolved.rms, fixed.rms, vary_only.rms));
  g_check(vary_only.flicker > 1.5 * resolved.flicker && fixed.flicker < 1e-6,
          nc::Num("shafts: a per-frame noise nothing averages boils (flicker %.5f a frame); the history takes it to %.5f", vary_only.flicker, resolved.flicker));
  // moving camera: the sun and the scene turn together by 0.007 of the picture a frame (0.5 degrees of a 70 degree picture), the history follows by the sun's move
  const Run clean_moving_fixed = RunShafts(false, false, true, 14, 0.007, 0.0);
  const Run clean_moving = RunShafts(true, true, true, 14, 0.007, 0.0);
  const Metrics moving_fixed = Compare(RunShafts(false, false, false, 14, 0.007, 0.0), clean_moving_fixed, false);
  const Metrics moving = Compare(RunShafts(true, true, false, 14, 0.007, 0.0), clean_moving, false);
  g_check(moving.rms < 0.75 * moving_fixed.rms,
          nc::Num("shafts, turning camera (0.007 of the picture a frame): the history's noise rms %.5f against the fixed pattern's %.5f (%.2f of it)", moving.rms, moving_fixed.rms, moving.rms / std::max(moving_fixed.rms, 1e-9)));
  // parallax: a skyline layer that moves 0.003 of the picture a frame faster than the sun: the history trails it; against the frame's own picture (what no history would show) the trail is bounded
  const Run own = RunShafts(true, false, true, 14, 0.007, 0.003);       // the frame's own expectation: what a history-free pass shows without its noise
  const Run trailed = RunShafts(true, true, true, 14, 0.007, 0.003);    // the same with the history: only the ghost differs
  const double ghost = Worst(trailed, own);
  if (g_check.print) {
    std::printf("  shafts, a layer moving 0.003 of the picture a frame faster than the sun: the history's ghost is at most %.4f of the brightness (the clamp's margin %.2f)\n", ghost, double(nr::kShaftsClampMargin));
  }
  g_check(ghost < 0.06, nc::Num("shafts, a layer moving faster than the sun by 0.003 of the picture a frame: the history trails it by at most %.4f of the brightness (the image's range is 0 to 1)", ghost));
  // a jump of the sun (a cut) keeps no history
  g_check(!nr::ShaftsKeepsHistory(0.2f, 0.0f, 1.0f) && nr::ShaftsKeepsHistory(0.007f, 0.0f, 1.8f) && nr::ShaftsHistoryWeight(0) == 0.0f && nr::ShaftsHistoryWeight(40) == nr::kShaftsHistoryWeight,
          "the shafts' history is dropped when the sun jumps by more than 15% of the image's height, and its weight ramps from the plain mean to its cap");
}

// The shafts pass recreates both history images when its size changes. New images start empty. This checks the host path (shafts.cpp EnsureImages +
// RecordTemporal) as a twin, written from the source (the statements are pinned in TestSources below): a frame at a new size must have weight 0, and the frame after it the plain mean of one frame
// (not a leftover of the old counters).
struct ShaftsHost {
  bool valid = false;        // hist_valid_
  uint64_t frame_of = 0;     // hist_frame_
  bool pause_of = false;     // hist_pause_
  uint32_t legacy_steps_of = 0;  // hist_legacy_steps_
  float sun_of[2] = {};      // hist_sun_
  uint32_t frames = 0;       // hist_frames_
  uint32_t image[2] = {0, 0};  // the size of the history images
  uint64_t frame = 0;
  float weight_last = -1.0f;
  bool keep_last = false;
  // One frame at `w` x `h` with the sun at (sun_u, sun_v). `ensure_invalidates` is the fix: EnsureImages tells the history that it made the images again.
  void Frame(uint32_t w, uint32_t h, float sun_u, float sun_v, bool ensure_invalidates, bool pause = false, uint64_t skip = 0, uint32_t legacy_steps = 0) {
    frame += 1 + skip;
    if (image[0] != w || image[1] != h) {
      image[0] = w;
      image[1] = h;  // HostPasses::EnsureImage made new textures: undefined contents, layout unknown (RecordTemporal's own size test compares the images with the plan: it can never differ here)
      if (ensure_invalidates) {
        valid = false;
        frames = 0;
      }
    }
    const float shift_u = sun_of[0] - sun_u;
    const float shift_v = sun_of[1] - sun_v;
    const float aspect = float(w) / float(h);
    const bool keep = valid && frame_of + 1 == frame && pause_of == pause && legacy_steps_of == legacy_steps &&
                      std::isfinite(shift_u) && std::isfinite(shift_v) && nr::ShaftsKeepsHistory(shift_u, shift_v, aspect);
    keep_last = keep;
    weight_last = keep ? nr::ShaftsHistoryWeight(frames) : 0.0f;  // push.sun[2]
    valid = true;
    frame_of = frame;
    pause_of = pause;
    legacy_steps_of = legacy_steps;
    sun_of[0] = sun_u;
    sun_of[1] = sun_v;
    frames = keep ? std::min(frames + 1u, 64u) : 1u;
  }
};

void TestShaftsHistoryGate() {
  // a steady run: no history on the first frame, then the plain mean of 1 frame (1/2), then of 2 (the cap)
  ShaftsHost host;
  host.Frame(960, 540, 0.5f, 0.2f, true);
  const bool first_none = !host.keep_last && host.weight_last == 0.0f;
  host.Frame(960, 540, 0.5f, 0.2f, true);
  const float second = host.weight_last;
  host.Frame(960, 540, 0.5f, 0.2f, true);
  const float third = host.weight_last;
  g_check(first_none && host.keep_last && std::fabs(second - 0.5f) < 1e-6f && std::fabs(third - nr::kShaftsHistoryWeight) < 1e-6f && host.frames == 3u,
          nc::Num("the shafts' history gate: no history on the first frame, weight %.2f on the second (the mean of two), %.2f on the third (the cap)", double(second), double(third)));
  // the images change size (render scale, window): the next frame has NO history (weight 0) and the one after it the mean of two frames again
  ShaftsHost sized;
  sized.Frame(960, 540, 0.5f, 0.2f, true);
  sized.Frame(960, 540, 0.5f, 0.2f, true);
  sized.Frame(960, 540, 0.5f, 0.2f, true);
  const bool had = sized.keep_last && sized.weight_last == nr::kShaftsHistoryWeight;
  sized.Frame(1280, 720, 0.5f, 0.2f, true);  // the images are made again at the new size
  const bool zero_after_size = !sized.keep_last && sized.weight_last == 0.0f;
  sized.Frame(1280, 720, 0.5f, 0.2f, true);
  const float after = sized.weight_last;
  g_check(had && zero_after_size && sized.keep_last && std::fabs(after - 0.5f) < 1e-6f,
          nc::Num("a size change of the shafts' image forces weight 0 on the next frame (the history had %.2f before), and the frame after it starts again at the mean of two (%.2f)", double(nr::kShaftsHistoryWeight), double(after)));
  // Without invalidation, the gate alone reads the new, never-written image at the cap's weight.
  ShaftsHost bug;
  bug.Frame(960, 540, 0.5f, 0.2f, false);
  bug.Frame(960, 540, 0.5f, 0.2f, false);
  bug.Frame(960, 540, 0.5f, 0.2f, false);
  bug.Frame(1280, 720, 0.5f, 0.2f, false);
  g_check(bug.keep_last && bug.weight_last == nr::kShaftsHistoryWeight,
          "without the invalidation the gate keeps the history across a size change at its full weight: this is why EnsureImages must clear it (the sources are pinned below)");
  // a second change right after the first, and a change back to the first size, still start from nothing each time
  ShaftsHost churn;
  churn.Frame(960, 540, 0.5f, 0.2f, true);
  churn.Frame(960, 540, 0.5f, 0.2f, true);
  churn.Frame(1280, 720, 0.5f, 0.2f, true);
  const bool a = !churn.keep_last && churn.weight_last == 0.0f;
  churn.Frame(960, 540, 0.5f, 0.2f, true);
  const bool b = !churn.keep_last && churn.weight_last == 0.0f;
  churn.Frame(960, 540, 0.5f, 0.2f, true);
  g_check(a && b && churn.keep_last && std::fabs(churn.weight_last - 0.5f) < 1e-6f, "a size change back and forth forces weight 0 at each change");
  // the other reasons to start again: a gap of a frame, another kind of view, a sun that jumped or is not a number
  ShaftsHost reasons;
  reasons.Frame(960, 540, 0.5f, 0.2f, true);
  reasons.Frame(960, 540, 0.5f, 0.2f, true, false, 1);  // a frame without the pass in between
  const bool gap = !reasons.keep_last;
  reasons.Frame(960, 540, 0.5f, 0.2f, true);
  reasons.Frame(960, 540, 0.5f, 0.2f, true, true);  // the pause view
  const bool pause = !reasons.keep_last;
  reasons.Frame(960, 540, 0.5f, 0.2f, true, true);
  reasons.Frame(960, 540, 0.9f, 0.2f, true, true);  // the sun jumped across the picture
  const bool jump = !reasons.keep_last;
  reasons.Frame(960, 540, 0.9f, 0.2f, true, true);
  const bool steady_again = reasons.keep_last;
  reasons.Frame(960, 540, std::nanf(""), 0.2f, true, true);
  const bool not_a_number = !reasons.keep_last && reasons.weight_last == 0.0f;
  g_check(gap && pause && jump && steady_again && not_a_number, "the history is not kept over a gap of a frame, a change of the kind of view, a jump of the sun or a sun that is no number");
  ShaftsHost steps;
  steps.Frame(960, 540, 0.5f, 0.2f, true);
  steps.Frame(960, 540, 0.5f, 0.2f, true, false, 0, 32);
  const bool reset_steps = !steps.keep_last && steps.weight_last == 0.0f;
  steps.Frame(960, 540, 0.5f, 0.2f, true, false, 0, 32);
  g_check(reset_steps && steps.keep_last && steps.weight_last == 0.5f, "a change of shafts march steps restarts history at the same image size");
  ShaftsHost capped;
  for (int f = 0; f < 100; ++f) {
    capped.Frame(960, 540, 0.5f, 0.2f, true);
  }
  g_check(capped.frames == 64u, "the frame count stops at 64");
}

// ---------------------------------------------------------------------------
// the cone: the finished image (two a-trous passes) averaged with the last frame's result, texel for texel, clamped to the 3 x 3 range
// ---------------------------------------------------------------------------

constexpr double kBand = 12.0;  // the cone's penumbra on the panel, in texels (a part half a metre off: about 8 to 12)

// The share of the cone's four rays that hit the part: ray k's offset across the edge is r cos(angle); the edge's offset at texel column x is d(x) = 2 (x - x0) / kBand - 1 (-1 .. 1 across the band).
double ConeOffsetD(double x, double x0) { return std::clamp(2.0 * (x - x0) / kBand - 1.0, -1.2, 1.2); }
float ConeWeight(int x, int y, uint32_t phase, double x0) {
  const float turn = rt::ConeRotation(uint32_t(x + 100), uint32_t(y), phase);
  int hits = 0;
  for (int ray = 0; ray < 4; ++ray) {
    const float angle = 6.283185307179586f * (turn + 0.25f * float(ray));
    hits += (rt::ConeRadius(ray) * std::cos(angle) > float(ConeOffsetD(x, x0))) ? 1 : 0;
  }
  return float(hits) / 4.0f;
}
double ConeTruth(double x, double x0) {
  double sum = 0.0;
  for (int t = 0; t < 512; ++t) {
    const double turn = (double(t) + 0.5) / 512.0;
    int hits = 0;
    for (int ray = 0; ray < 4; ++ray) {
      hits += (rt::ConeRadius(ray) * std::cos(2.0 * kPi * (turn + 0.25 * double(ray))) > ConeOffsetD(x, x0)) ? 1 : 0;
    }
    sum += double(hits) / 4.0;
  }
  return sum / 512.0;
}

// An a-trous pass of the denoise at full strength (the band is wider than the second pass's 10 texels): the kernel 1 2 1 / 2 4 2 / 1 2 1 with taps `step` texels apart, the edge clamped.
Image Atrous(const Image& in, int step) {
  Image out;
  out.periodic = false;
  for (int y = 0; y < kN; ++y) {
    for (int x = 0; x < kN; ++x) {
      double sum = 0.0, w = 0.0;
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
          const double k = (dx == 0 ? 2.0 : 1.0) * (dy == 0 ? 2.0 : 1.0);
          sum += k * double(in.At(x + dx * step, y + dy * step));
          w += k;
        }
      }
      out.At(x, y) = float(sum / w);
    }
  }
  return out;
}

Run RunCone(bool vary, bool history, bool noise_free, int frames, double speed, bool stale_rule = true) {
  Run run;
  Image prev;
  prev.periodic = false;
  bool have = false;
  uint32_t held = 0;
  for (int f = 0; f < frames; ++f) {
    const double x0 = 16.0 + speed * double(f);
    Image trace;
    trace.periodic = false;
    for (int y = 0; y < kN; ++y) {
      for (int x = 0; x < kN; ++x) {
        trace.At(x, y) = noise_free ? float(ConeTruth(double(x), x0)) : ConeWeight(x, y, vary ? uint32_t(f) & hit::kPhaseMask : 0u, x0);
      }
    }
    Image finished = Atrous(Atrous(trace, 1), 2);
    finished.periodic = false;
    Image result = finished;
    if (history && have) {
      const double keep = double(nr::ConeHistoryWeight(held));
      for (int y = 0; y < kN; ++y) {
        for (int x = 0; x < kN; ++x) {
          float lo = finished.At(x, y), hi = lo;
          for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
              lo = std::min(lo, finished.At(x + dx, y + dy));
              hi = std::max(hi, finished.At(x + dx, y + dy));
            }
          }
          const float raw = prev.At(x, y);
          const float h = std::clamp(raw, lo - nr::kConeClampMargin, hi + nr::kConeClampMargin);
          const double kept = keep * (stale_rule ? double(nr::StaleKeep(std::fabs(raw - finished.At(x, y)), nr::kConeStaleFrom, nr::kConeStaleTo)) : 1.0);  // the shader's stale rule
          result.At(x, y) = float(double(finished.At(x, y)) + (double(h) - double(finished.At(x, y))) * kept);
        }
      }
    }
    held = (history && have) ? std::min(held + 1u, 64u) : 0u;
    run.before_last = run.last;
    run.last = result;
    run.last.periodic = false;
    prev = result;
    prev.periodic = false;
    have = true;
  }
  return run;
}

// Where the ramp (along row 32) crosses 0.5: the history's trail shows as a shift of the crossing.
double Crossing(const Run& r) {
  for (int x = 1; x < kN; ++x) {
    const double a = double(r.last.At(x - 1, 32)), b = double(r.last.At(x, 32));
    if (a >= 0.5 && b < 0.5) {
      return double(x - 1) + (a - 0.5) / (a - b);
    }
  }
  return -1.0;
}

void TestCone() {
  const auto turn = [](int x, int y, uint32_t f) { return std::pair<float, float>(rt::ConeRotation(uint32_t(x + 100), uint32_t(y), f & hit::kPhaseMask), 0.0f); };
  const nc::PerFrame p = nc::PerFrameOf(turn, 0, 104);
  g_check(p.changed > 0.99 && p.step_spread < 1e-4 && std::fabs(p.mean - 0.5) < 0.01,
          nc::Num("the cone's turn changes at every texel every frame (%.3f: the golden step of the phase) and takes the same step at every texel (%.6f)", p.changed, p.step_spread));
  // No short period. A phase that wraps at 8 keeps a third of the noise as a 7.5 Hz shimmer under the history's weight of 0.75 (0.25 / |1 - 0.75 e^(-j pi / 4)| = 0.35); the phase counts to 1024 now.
  const uint32_t period = nc::ShortestPeriod(turn, 104);
  const double gain_8 = 0.25 / std::abs(std::complex<double>(1.0, 0.0) - 0.75 * std::polar(1.0, -kPi / 4.0));
  g_check(period == 0 && std::fabs(gain_8 - 0.35) < 0.01, nc::Num("the cone's turn repeats with no period under 128 frames (found %u; the old phase of 8 frames would keep %.2f of its fundamental under the history)", period, gain_8));
  // a still view
  const Run clean_fixed = RunCone(false, false, true, 14, 0.0);
  const Run clean_resolved = RunCone(true, true, true, 14, 0.0);
  const Metrics fixed = Compare(RunCone(false, false, false, 14, 0.0), clean_fixed, false);
  const Metrics vary_only = Compare(RunCone(true, false, false, 14, 0.0), clean_fixed, false);
  const Metrics resolved = Compare(RunCone(true, true, false, 14, 0.0), clean_resolved, false);
  if (g_check.print) {
    std::printf("  cone, still: fixed noise rms %.5f flicker %.5f | per-frame only rms %.5f flicker %.5f | + history rms %.5f flicker %.5f (of a weight of 1, after the two a-trous passes)\n", fixed.rms, fixed.flicker,
                vary_only.rms, vary_only.flicker, resolved.rms, resolved.flicker);
  }
  g_check(resolved.rms < 0.6 * fixed.rms,
          nc::Num("cone, still view: after 14 frames the history leaves a noise rms of %.5f against the fixed pattern's %.5f (%.2f of it) after the two a-trous passes", resolved.rms, fixed.rms, resolved.rms / fixed.rms));
  g_check(vary_only.flicker > 1.4 * resolved.flicker && fixed.flicker < 1e-6,
          nc::Num("cone: a per-frame pattern the a-trous passes alone resolve flickers by %.5f a frame; the history takes it to %.5f", vary_only.flicker, resolved.flicker));
  g_check(vary_only.rms < 0.05 && fixed.rms < 0.05, nc::Num("(the a-trous passes' residual is small either way: %.4f varying, %.4f fixed, of a weight of 1)", vary_only.rms, fixed.rms));
  // a moving view: the ramp moves by 1.2 texels a frame (0.5 degrees a frame against a 2.5 degree cone is a fifth of the half cone, about a texel and a half of this 12 texel band)
  const Run clean_moving_fixed = RunCone(false, false, true, 14, 1.2);
  const Run clean_moving = RunCone(true, true, true, 14, 1.2);
  const Metrics moving_fixed = Compare(RunCone(false, false, false, 14, 1.2), clean_moving_fixed, false);
  const Metrics moving = Compare(RunCone(true, true, false, 14, 1.2), clean_moving, false);
  const Run own = RunCone(true, false, true, 14, 1.2);  // the frame's own expectation: what a history-free pass shows without its noise
  const double ghost = Worst(clean_moving, own);
  const double trail = Crossing(clean_moving) - Crossing(own);
  if (g_check.print) {
    std::printf("  cone, ramp moving 1.2 texels a frame: fixed noise rms %.5f | history noise rms %.5f flicker %.5f | the history's trail: worst %.4f of the weight, the 50%% point %.2f texels behind (the ramp is %.0f wide)\n",
                moving_fixed.rms, moving.rms, moving.flicker, ghost, trail, kBand);
  }
  // moving, the history must not cost more than it saves: its total error against the frame's own expectation (noise and trail together) stays within the fixed pattern's noise
  const Run moving_noisy = RunCone(true, true, false, 14, 1.2);
  double total2 = 0.0, fixed2 = 0.0;
  const Run moving_fixed_run = RunCone(false, false, false, 14, 1.2);
  for (size_t i = 0; i < own.last.v.size(); ++i) {
    total2 += (double(moving_noisy.last.v[i]) - double(own.last.v[i])) * (double(moving_noisy.last.v[i]) - double(own.last.v[i]));
    fixed2 += (double(moving_fixed_run.last.v[i]) - double(own.last.v[i])) * (double(moving_fixed_run.last.v[i]) - double(own.last.v[i]));
  }
  const double total_rms = std::sqrt(total2 / double(own.last.v.size())), fixed_total = std::sqrt(fixed2 / double(own.last.v.size()));
  g_check(total_rms < 1.25 * fixed_total,
          nc::Num("cone, the ramp moving: the history's total error (its noise and its trail) is %.5f against the fixed pattern's noise alone %.5f (%.2f of it): the history is not worse than none while the view moves", total_rms, fixed_total,
                  total_rms / fixed_total));
  // the unclamped history would trail by weight / (1 - weight) frames of motion
  const double trail_unclamped = double(nr::kConeHistoryWeight) / (1.0 - double(nr::kConeHistoryWeight)) * 1.2;
  g_check(std::fabs(trail) < 0.4 * trail_unclamped && std::fabs(trail) < 0.15 * kBand && ghost < 0.2,
          nc::Num("cone, the ramp moving 1.2 texels a frame: the history trails it by %.2f texels (an unclamped history of this weight: %.1f; the ramp is %.0f wide) and its worst difference from the frame's own value is %.3f of the weight: "
                  "the clamp bounds the trail",
                  std::fabs(trail), trail_unclamped, kBand, ghost));
  g_check(std::fabs(nr::ConeHistoryWeight(0) - 0.5f) < 1e-6 && nr::ConeHistoryWeight(1) < nr::ConeHistoryWeight(2) + 1e-6 && nr::ConeHistoryWeight(50) == nr::kConeHistoryWeight,
          "the cone history's weight ramps from the plain mean of two frames to its cap");
}

// ---------------------------------------------------------------------------
// The histories at pan and orbit speeds
// ---------------------------------------------------------------------------
// The ghost check's pan (the camera turns 2.5 degrees a frame: 45 to 100 pixels) and orbit (2.25 degrees a frame around the car: its reflections move a whole cone's width a frame) FAILED on 2026-11-23, and the cause
// was not a history: the two takes were a half millisecond apart (noise_ghost_check.py). The twins above measure the ghosts at the speeds the histories were designed for (a texel a frame, 0.5 degrees); this test
// measures them at the speeds of that pan and orbit, so that the claim "the clamp and the stale rule bound the ghost at ANY speed" is a number. Each effect also has a POSITIVE CONTROL: the same run with its guards off
// trails by far more, so the test can see a ghost where there is one (a loosened clamp or a stale rule that never fires fails the bound).
void TestFastMotion() {
  // the cone: the ramp moves 2.4, 3.6, 5.4 and 6.4 texels a frame (12 texel band: the last is more than half the band a frame; 7 frames keep the ramp in the picture)
  double worst_cone = 0.0, worst_trail = 0.0;
  for (const double speed : {2.4, 3.6, 5.4, 6.4}) {
    const Run history = RunCone(true, true, true, 7, speed);
    const Run own = RunCone(true, false, true, 7, speed);
    worst_cone = std::max(worst_cone, Worst(history, own));
    worst_trail = std::max(worst_trail, std::fabs(Crossing(history) - Crossing(own)));
  }
  const Run no_stale = RunCone(true, true, true, 7, 2.4, false);
  const Run own_slow = RunCone(true, false, true, 7, 2.4);
  const double control_trail = std::fabs(Crossing(no_stale) - Crossing(own_slow));
  if (g_check.print) {
    std::printf("  cone at 2.4 to 6.4 texels a frame: worst difference %.4f of the weight, the 50%% point trails by %.2f texels at most | without the stale rule (2.4): %.2f texels\n", worst_cone, worst_trail, control_trail);
  }
  g_check(worst_cone < 0.03 && worst_trail < 0.1,
          nc::Num("cone at pan and orbit speeds (2.4 to 6.4 texels a frame, a fifth to more than half of the 12 texel band): the history differs from the frame's own value by at most %.4f of the weight and the ramp's 50%% point trails by %.2f texels",
                  worst_cone, worst_trail));
  g_check(control_trail > 0.4 && control_trail > 4.0 * worst_trail,
          nc::Num("(control) the same ramp at 2.4 texels a frame with the stale rule off is trailed by %.2f texels: the test sees a ghost where the rule is missing", control_trail));
  // the contact shadows: an edge moves 3 and 6 texels a frame and the history is read at the WRONG place (no reprojection: the worst case of a reprojection that misses): the clamp's margin times the weight bounds the
  // ghost; a margin of 1 does not
  const auto edge_ghost = [](int speed, float margin) {
    Image prev;
    bool have = false;
    int age = 0;
    double worst_far = 0.0;
    for (int f = 0; f < 8; ++f) {
      Image raw;
      raw.periodic = false;
      const int edge = 12 + speed * f;
      for (int y = 0; y < kN; ++y) {
        for (int x = 0; x < kN; ++x) {
          raw.At(x, y) = x < edge ? 0.0f : 1.0f;
        }
      }
      Image filtered = Filter(raw);
      filtered.periodic = false;
      const double weight = have ? 1.0 - 1.0 / double(std::min(age + 2, 12)) : 0.0;
      Image result = Accumulate(filtered, have ? &prev : nullptr, weight, 0.0, 0.0, margin);
      result.periodic = false;
      if (have) {
        for (int x = 0; x < kN; ++x) {
          if (std::abs(x - edge) >= 3) {
            worst_far = std::max(worst_far, std::fabs(double(result.At(x, 32)) - double(filtered.At(x, 32))));
          }
        }
      }
      prev = result;
      have = true;
      age = std::min(age + 1, 12);
    }
    return worst_far;
  };
  const double contact_fast = std::max(edge_ghost(3, kAoClampMargin), edge_ghost(6, kAoClampMargin));
  const double contact_control = edge_ghost(6, 1.0f);
  if (g_check.print) {
    std::printf("  contact edge at 3 and 6 texels a frame with a history read at the wrong place: ghost %.3f at most (bound %.3f) | margin 1: %.3f\n", contact_fast, (1.0 - 1.0 / 12.0) * double(kAoClampMargin), contact_control);
  }
  g_check(contact_fast <= (1.0 - 1.0 / 12.0) * double(kAoClampMargin) + 0.01,
          nc::Num("contact shadows, an edge moving 3 and 6 texels a frame with no reprojection at all: the ghost is at most %.3f (the clamp's margin %.2f times the weight %.3f): a pan cannot make it more", contact_fast, double(kAoClampMargin),
                  1.0 - 1.0 / 12.0));
  g_check(contact_control > 0.5 && contact_control > 5.0 * contact_fast, nc::Num("(control) the same with a clamp margin of 1 leaves a ghost of %.3f: the test sees a ghost where the clamp is missing", contact_control));
  // the shafts: the camera turns 0.06 of the picture a frame (about 4 degrees of a 70 degree picture) and a layer moves 0.02 of the picture a frame faster than the sun (the shift is the sun's, a texel far from the sun
  // turns by more: rectilinear); the clamp's margin and the stale rule bound the trail; without them it is a ghost
  const Run own_shafts = RunShafts(true, false, true, 7, 0.06, 0.02);
  const double shafts_fast = Worst(RunShafts(true, true, true, 7, 0.06, 0.02), own_shafts);
  const double shafts_control = Worst(RunShafts(true, true, true, 7, 0.06, 0.02, false), own_shafts);
  if (g_check.print) {
    std::printf("  shafts, the camera turning 0.06 of the picture a frame, a layer 0.02 faster: ghost %.4f of the brightness at most | guards off: %.4f\n", shafts_fast, shafts_control);
  }
  g_check(shafts_fast < 0.03, nc::Num("shafts at the speed of the pan (0.06 of the picture a frame, a layer 0.02 faster than the sun): the history trails it by at most %.4f of the brightness (the clamp's margin is %.2f)", shafts_fast, double(nr::kShaftsClampMargin)));
  g_check(shafts_control > 0.08 && shafts_control > 3.0 * shafts_fast, nc::Num("(control) the same with the clamp and the stale rule off trails by %.4f: the test sees a ghost where the guards are missing", shafts_control));
}

// ---------------------------------------------------------------------------
// CHECK 2: the upscaler's jitter in a pinned still
// ---------------------------------------------------------------------------

void Frame(int64_t update) {
  sn::SetUpdate(update);
  sn::OnHandOver();
  sn::OnGuestSwap();
  sn::BeginFrame();
}

// temporal.cpp: jitter_index = Active ? NoiseIndex(fallback) % phases : fallback % phases (was Index(fallback) % phases)
uint32_t JitterIndex(bool noise_index, uint64_t fallback, uint32_t phases) {
  return uint32_t(sn::Active() ? (noise_index ? sn::NoiseIndex(fallback) : sn::Index(fallback)) % phases : fallback % phases);
}

void TestJitter() {
  sn::Rearm();
  sn::SetCountHeld(true);
  constexpr uint32_t kPhases = 8;
  bool seen_new[kPhases] = {}, seen_old[kPhases] = {};
  for (int k = 0; k < 16; ++k) {
    Frame(7);  // a pinned still: update 7 in every frame
    seen_new[JitterIndex(true, 9000 + uint64_t(k), kPhases)] = true;
    seen_old[JitterIndex(false, 9000 + uint64_t(k), kPhases)] = true;
    sn::OnPresent();
  }
  int visited_new = 0, visited_old = 0;
  for (uint32_t i = 0; i < kPhases; ++i) {
    visited_new += seen_new[i] ? 1 : 0;
    visited_old += seen_old[i] ? 1 : 0;
  }
  g_check(visited_new == int(kPhases) && visited_old == 1,
          nc::Num("a pinned still walks %d of the upscaler's %u jitter phases in 16 frames (the scene's number alone stood on %d: one sub-pixel offset for ever)", visited_new, kPhases, visited_old));
  // a running scene and a frame outside a scene are as they were
  bool running = true;
  for (int64_t u = 40; u < 52; ++u) {
    Frame(u);
    running = running && JitterIndex(true, 1, kPhases) == JitterIndex(false, 1, kPhases) && JitterIndex(true, 1, kPhases) == uint32_t(u % int64_t(kPhases));
    sn::OnPresent();
  }
  g_check(running, "a running scene (a new update every frame): the jitter is the update number mod the phases, as before");
  sn::SetUpdate(-1);
  g_check(JitterIndex(true, 77, kPhases) == 77u % kPhases, "outside a scene the jitter follows the renderer's own count, as before");
  // the switch: mcla_gpu_noise_held false gives the scene's number alone back
  sn::Rearm();
  Frame(7);
  sn::OnPresent();
  Frame(7);
  sn::SetCountHeld(false);
  const bool off = JitterIndex(true, 1, kPhases) == 7u % kPhases;
  sn::SetCountHeld(true);
  const bool on = JitterIndex(true, 1, kPhases) == 8u % kPhases;
  sn::OnPresent();
  sn::SetUpdate(-1);
  g_check(off && on, "mcla_gpu_noise_held false: the jitter is the scene's number alone again; on, it counts the held frames");
}

// ---------------------------------------------------------------------------
// the numbers the effects' memory rests on, and the sources
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// How long the histories' images live (noise_resolve.h HistoryLifetime)
// ---------------------------------------------------------------------------

// The effect's side of the rule, as the three hosts do it: Frame() once a frame, kMake makes the images, kRelease gives back what is held. Counts the texture creations (a hitch and a VRAM spike each).
struct LifeSim {
  nr::HistoryLifetime life;
  bool held = false;
  uint32_t size = 0;
  int made = 0, freed = 0;
  void Frame(bool wanted, bool upscaler_gap, uint32_t want_size) {
    const nr::HistoryImages what = life.Frame(wanted, upscaler_gap, held, !held || size == want_size);
    if (what == nr::HistoryImages::kMake) {
      if (!held || size != want_size) {
        ++made;
        if (held) ++freed;
        held = true;
        size = want_size;
      }
    } else if (what == nr::HistoryImages::kRelease && held) {
      ++freed;
      held = false;
    }
  }
  void Plain(uint32_t s = 3840) { Frame(true, false, s); }
  void Upscaled(uint32_t s = 3840) { Frame(false, true, s); }
  void Off(uint32_t s = 3840) { Frame(false, false, s); }
};

void TestLifetime() {
  // an upscaler session with the pause menu opened and closed every 5 seconds (60 fps): the first plain frame makes the images, the 24 pause toggles after it find them, and they stay
  {
    LifeSim sim;
    for (int toggle = 0; toggle < 24; ++toggle) {
      for (int f = 0; f < 300; ++f) sim.Upscaled();
      for (int f = 0; f < 90; ++f) sim.Plain();
    }
    g_check(sim.made == 1 && sim.freed == 0 && sim.held, nc::Num("an upscaler session with a pause toggle every 5 s: the images are made %d time(s) and given back %d time(s) over 24 toggles (it was twice a toggle)", sim.made, sim.freed));
  }
  // a pause that is followed by a long drive: they stay for kHistoryKeepFrames frames of the effect's own passes, then go back, and are not made again by that
  {
    LifeSim sim;
    sim.Plain();
    int gone_at = -1;
    for (int f = 1; f <= int(nr::kHistoryKeepFrames) + 10; ++f) {
      sim.Upscaled();
      if (!sim.held && gone_at < 0) gone_at = f;
    }
    g_check(gone_at == int(nr::kHistoryKeepFrames) && sim.made == 1 && sim.freed == 1,
            nc::Num("after the last plain frame the images stay for kHistoryKeepFrames = %u frames of upscaled passes and go back on the %dth (made %d, freed %d)", nr::kHistoryKeepFrames, gone_at, sim.made, sim.freed));
    const int before = sim.made;
    for (int f = 0; f < 1000; ++f) sim.Upscaled();
    g_check(!sim.held && sim.made == before && sim.freed == 1, "and a long drive with the upscaler on after that holds nothing and makes nothing");
    sim.Plain();
    g_check(sim.held && sim.made == before + 1, "the next plain frame makes them again");
  }
  // a plain frame starts the count again
  {
    LifeSim sim;
    sim.Plain();
    for (int f = 0; f < int(nr::kHistoryKeepFrames) - 5; ++f) sim.Upscaled();
    sim.Plain();
    for (int f = 0; f < int(nr::kHistoryKeepFrames) - 5; ++f) sim.Upscaled();
    g_check(sim.held && sim.made == 1 && sim.freed == 0, "a plain frame in between starts the count over: two stretches of kHistoryKeepFrames - 5 upscaled frames keep the images");
  }
  // the setting turned off, or another picture size: back at once; the effect that cannot run (nothing wants it and no upscaler is the reason) too
  {
    LifeSim sim;
    sim.Plain();
    sim.Upscaled();
    sim.Off();
    g_check(!sim.held && sim.freed == 1, "the setting turned off (no upscaler to blame) gives the images back on that frame");
    LifeSim sized;
    sized.Plain(3840);
    for (int f = 0; f < 10; ++f) sized.Upscaled(3840);
    sized.Upscaled(2560);
    g_check(!sized.held && sized.freed == 1, "a picture size that changed while an upscaler runs gives the held images back on that frame");
    sized.Plain(2560);
    g_check(sized.held && sized.size == 2560 && sized.made == 2, "and the next plain frame makes them at the new size");
    LifeSim never;
    for (int f = 0; f < 100; ++f) never.Upscaled();
    g_check(!never.held && never.made == 0 && never.freed == 0, "an upscaler session that never had a plain frame makes nothing");
    LifeSim resized;
    resized.Plain(3840);
    resized.Plain(2560);
    g_check(resized.held && resized.size == 2560 && resized.made == 2 && resized.freed == 1, "a plain frame at another size remakes them (EnsureImage's own rule)");
  }
  // the rule's decisions
  {
    nr::HistoryLifetime life;
    g_check(life.Frame(true, false, false, true) == nr::HistoryImages::kMake && life.Frame(true, true, true, true) == nr::HistoryImages::kMake, "wanted: make (or keep what is the right size)");
    g_check(life.Frame(false, true, true, true) == nr::HistoryImages::kKeep && life.Frame(false, true, false, true) == nr::HistoryImages::kRelease, "an upscaler gap keeps what is held and releases nothing that is not");
    g_check(life.Frame(false, false, true, true) == nr::HistoryImages::kRelease && life.Frame(false, true, true, false) == nr::HistoryImages::kRelease, "no gap, or the wrong size: release");
  }
}

double Mib(uint64_t bytes) { return double(bytes) / (1024.0 * 1024.0); }

void TestMemory() {
  // 1080p: the occlusion is traced at the picture's size, the contact image is the picture's; 4K: the occlusion at half size (1920 x 1080), the contact image keeps the picture's size (Plan::SplitContact)
  const struct {
    const char* name;
    uint32_t w, h;
  } cases[] = {{"1080p", 1920, 1080}, {"4K", 3840, 2160}};
  if (g_check.print) {
    for (const auto& c : cases) {
      const uint32_t shafts_w = std::min(c.w / 2, 960u), shafts_h = std::min(c.h / 2, 540u);
      const uint32_t cone_w = c.w >= 2560 ? c.w / 2 : c.w, cone_h = c.w >= 2560 ? c.h / 2 : c.h;
      std::printf("  %s: contact history %.1f MiB (+ the filter's own image %.1f MiB where it was inside the apply), shafts %.2f MiB, cone %.1f MiB: %.1f MiB in all\n", c.name,
                  Mib(nr::ContactHistoryBytes(c.w, c.h)), Mib(nr::ContactFilterImageBytes(c.w, c.h)), Mib(nr::ShaftsHistoryBytes(shafts_w, shafts_h)), Mib(nr::ConeHistoryBytes(cone_w, cone_h)),
                  Mib(nr::ContactHistoryBytes(c.w, c.h) + nr::ContactFilterImageBytes(c.w, c.h) + nr::ShaftsHistoryBytes(shafts_w, shafts_h) + nr::ConeHistoryBytes(cone_w, cone_h)));
    }
  }
  g_check(nr::ContactHistoryBytes(1920, 1080) == 2ull * 1920 * 1080 * 4 && nr::ShaftsHistoryBytes(960, 540) == 2ull * 960 * 540 * 2 && nr::ConeHistoryBytes(1920, 1080) == 2ull * 1920 * 1080 * 8,
          "the memory model: R16G16_FLOAT x2, R16_FLOAT x2 and R16G16B16A16_FLOAT x2 at the images' sizes");
  g_check(Mib(nr::ShaftsHistoryBytes(960, 540)) < 2.1, nc::Num("the shafts' history is %.2f MiB at most (the image is capped at 960 x 540)", Mib(nr::ShaftsHistoryBytes(960, 540))));
}

void TestSources(const std::string& dir) {
  const std::string ao = nc::ReadFile(dir + "/ao.cpp");
  const std::string ao_h = nc::ReadFile(dir + "/ao.h");
  const std::string temporal_cs = nc::ReadFile(dir + "/hlsl/ao_temporal_ps.hlsl");
  const std::string shafts = nc::ReadFile(dir + "/shafts.cpp");
  const std::string shafts_ps = nc::ReadFile(dir + "/hlsl/shafts_temporal_ps.hlsl");
  const std::string scene = nc::ReadFile(dir + "/scene.cpp");
  const std::string volume = nc::ReadFile(dir + "/volumetrics.cpp");
  const std::string cone = nc::ReadFile(dir + "/car_rt_refl.cpp");
  const std::string denoise = nc::ReadFile(dir + "/hlsl/car_rt_refl_denoise_cs.hlsl");
  const std::string selfrefl = nc::ReadFile(dir + "/car_selfrefl.cpp");
  const std::string temporal = nc::ReadFile(dir + "/temporal.cpp");
  const std::string cmake = nc::ReadFile(dir + "/CMakeLists.txt");
  const std::string host_shaders = nc::ReadFile(dir + "/host_shaders.h");
  const std::string shader_blobs = nc::ReadFile(dir + "/host_shaders.cpp");
  const std::string src = dir + "/..";
  const std::string settings = nc::ReadFile(src + "/settings/generated/settings_gpu.h");
  const std::string manifest = nc::ReadFile(src + "/settings/generated/manifest.json");
  const std::string meta = nc::ReadFile(src + "/settings/generated/settings_meta.inc");
  const std::string pages = nc::ReadFile(src + "/mc_engine/menus/debug_menu_pages.cpp");
  if (ao.empty() || shafts.empty() || cone.empty() || denoise.empty() || settings.empty() || cmake.empty()) {
    g_check(false, "the sources could not be read (run the test with the src/gpu folder as its argument)");
    return;
  }
  const std::string decl = std::string("REX_") + "SETTING(bool, mcla_gpu_noise_resolve_no_upscaler, true,";
  g_check(nc::Has(settings, decl.c_str()) && nc::Has(settings, "inline auto& mcla_gpu_noise_resolve_no_upscaler = g_gpu.mcla_gpu_noise_resolve_no_upscaler;") && nc::Has(manifest, "\"mcla_gpu_noise_resolve_no_upscaler\": {") &&
              nc::Has(meta, "{\"mcla_gpu_noise_resolve_no_upscaler\", \"MCLA/GPU\"},") && nc::Has(pages, "NativeOnly(Bool(\"PM_RxDbgNoiseResolve\", \"mcla_gpu_noise_resolve_no_upscaler\""),
          "mcla_gpu_noise_resolve_no_upscaler: a live debug setting, on by default, in the settings header, its alias, the manifest, the meta list and the debug menu's FIXES page");
  // Each effect has a live debug setting, on by default, gated by the master history switch where the effect's plan is made.
  for (const char* effect : {"contact", "shafts", "cone"}) {
    const std::string name = std::string("mcla_gpu_noise_resolve_") + effect;
    const std::string def = std::string("REX_") + "SETTING(bool, " + name + ", true,";
    g_check(nc::Has(settings, def.c_str()) && nc::Has(settings, ("inline auto& " + name + " = g_gpu." + name + ";").c_str()) && nc::Has(manifest, ("\"" + name + "\": {").c_str()) &&
                nc::Has(meta, ("{\"" + name + "\", \"MCLA/GPU\"},").c_str()),
            name + ": a live debug setting, on by default, in the settings header, its alias, the manifest and the meta list (the arms of the ghost check)");
  }
  g_check(nr::ResolveOn(true, true) && !nr::ResolveOn(true, false) && !nr::ResolveOn(false, true) && !nr::ResolveOn(false, false),
          "ResolveOn: an effect resolves only while the master switch and its own are both on (the master off wins: OFF is still every effect's fixed pattern)");
  // With no stencil plane view the history pass reads no vehicle. The noise holds only when the pass cannot be recorded.
  // Check Run's decision and the shaders' empty-slot answers below.
  g_check(!nr::Varies(false, false) && nr::FrameTerm(false, false, 77, 1023) == 0u && nr::FrameTerm(false, true, 77, 1023) == 77u && nr::FrameTerm(true, false, 77, 1023) == 77u,
          "the noise of an effect with its own history moves while the history runs, holds while it does not (Varies)");
  // The march uses the contact history. The traced sun also has its own v2 visibility filter.
  g_check(nc::Has(ao, "noise_resolve::Varies(plan.upscaler, plan.contact_history) ? base.slots2[1] : (base.slots2[1] & ao_stable::kBlueNoiseFlag)") &&
              nc::Has(ao, "const bool denoise_visibility = RtDenoise::V2Enabled();") &&
              nc::Has(ao, "in.sun_frame = noise_resolve::Varies(plan.upscaler, plan.contact_history || denoise_visibility) ? uint32_t(scene_noise::NoiseIndex(frame_) & 1023) : 0u;") &&
              !nc::Has(ao, "plan.upscaler ? base.slots2[1]"),
          "ao.cpp: the march and traced sun advance for the upscaler or contact history, and the traced sun also advances for v2 visibility denoising");
  g_check(nc::Has(ao, "plan.contact_history = contact && !plan.contact_bend && !upscaler_running && noise_resolve::ResolveOn(larecomp::settings::mcla_gpu_noise_resolve_no_upscaler.Get(), larecomp::settings::mcla_gpu_noise_resolve_contact.Get()) &&\n                         larecomp::settings::mcla_gpu_ao_history.Get() >= 2 &&") &&
              nc::Has(ao_h, "bool ContactFilterInApply() const { return !contact_bend && !contact_history && ao_size::ContactFilterInApply(contact.fast, SizeChoice()); }"),
          "the contact history runs only with no temporal upscaler, the switch on, the occlusion's history length 2 or more and no contact debug picture; the filter is a pass of its own then");
  {
    const std::string march = AoFunction(ao, "AmbientOcclusion::RecordContact(");
    const std::string history = AoFunction(ao, "AmbientOcclusion::RecordContactHistory(");
    const size_t filter = march.find("DrawPass(list, contact_dn, denoise, push);");
    const size_t call = march.find("RecordContactHistory(list, plan, base, contact_dn, contact_depth);");
    g_check(filter < call && call != std::string::npos &&
                nc::Has(history, "accumulate = Pipeline(stencil_ms_ ? kVTemporalMs : kVTemporal);") &&
                nc::Has(history, "push.slots[2] = filtered.slot;") &&
                nc::Has(history, "push.slots2[2] |= (use.on ? kHistoryFlag : 0u) | (trigger_pause_ ? kVehiclesAsWorldFlag : 0u) | kContactHistoryFlag;") &&
                nc::Has(history, "DrawPass(list, history_out, accumulate, push);") &&
                nc::Has(ao, "constexpr uint32_t kContactHistoryFlag = 1u << 22;"),
            "the contact image's history is the occlusion's own temporal pass (the same pipeline, ao_temporal_ps) over the contact filter's result, in the flag mode of bit 22");

    std::string run = AoFunction(ao, "AmbientOcclusion::Run(const ResolveCache::Summary& summary");
    const std::regex decide_re(R"(plan\.contact_history\s*=\s*plan\.contact_history\s*&&\s*noise_resolve::ContactHistoryRuns\s*\(\s*true\s*,\s*Pipeline\s*\(\s*\w+\s*\?\s*kVTemporalMs\s*:\s*kVTemporal\s*\)\s*!=\s*nullptr\s*\))");
    std::smatch decision;
    const size_t decide = std::regex_search(run, decision, decide_re) ? size_t(decision.position()) : std::string::npos;
    const size_t ensure = run.find("EnsureImages(plan)");
    // The cabin hint needs stencil IDs. The optional stencil input elsewhere is passed as data.
    const std::string cabin = "if ((contact || match_gi_samples) && car_frame_ && summary.stencil_slot != kNoSlot)";
    const size_t cabin_at = run.find(cabin);
    if (cabin_at != std::string::npos) run.erase(cabin_at, cabin.size());
    const std::regex stencil_test(R"(\b(if|while|return)\b[^;{}]*\bstencil_slot_?\b|\bstencil_slot_?\b\s*(==|!=)|(==|!=)\s*(summary\.)?\bstencil_slot_?\b)");
    const bool gated_call = nc::Has(march, "if (plan.contact_history) { if (const HostImage* history = RecordContactHistory(") &&
                            Matches(march, std::regex(R"(\bRecordContactHistory\s*\()")) == 1;
    const bool stencil_input = nc::Has(history, "push.slots2[3] = stencil_slot_;") &&
                               Matches(history, std::regex(R"(\bstencil_slot_?\b)")) == 1;
    const bool history_returns = nc::Has(history, "if (!accumulate || !h.image[0].texture || !h.image[1].texture) { return nullptr; }") &&
                                 nc::Has(history, "return &history_out;") &&
                                 Matches(history, std::regex(R"(\breturn\b)")) == 3;  // includes the motion lambda
    g_check(decide < ensure && ensure != std::string::npos &&
                Matches(run, std::regex(R"(\bplan\.contact_history\s*(?:[&|^]?=(?!=)))")) == 1 &&
                !std::regex_search(run, stencil_test) && gated_call && stencil_input && history_returns,
            "ao.cpp: Run keeps the contact history exactly when its pass is made (ContactHistoryRuns, before EnsureImages) and neither it nor RecordContactHistory gives up for a missing stencil plane view");
    const std::string choose = AoFunction(ao, "AmbientOcclusion::ChooseContactHistory(");
    const std::regex choice_re(R"(const\s+HistoryUse\s+(\w+)\s*=\s*ChooseContactHistory\s*\(\s*plan\s*\))");
    std::smatch chosen;
    const bool choice_used = std::regex_search(history, chosen, choice_re) &&
        history.find(chosen[1].str() + ".on ? kHistoryFlag : 0u") != std::string::npos &&
        history.find(chosen[1].str() + ".on ? history_in.slot : depth.slot") != std::string::npos;
    g_check(choice_used && nc::Has(choose, "h.frame + 1 != frame_") &&
                nc::Has(choose, "use.on = true;") && nc::Has(choose, "return use;"),
            "legacy history chooses whether its previous image may be read and uses that decision in the shader flags");
    const std::regex bend_raw(R"(if\s*\(\s*plan\.contact_bend\s*\|\|\s*diagnostic\s*!=\s*0\s*\)\s*\{[^{}]*\breturn\s*\{\s*&contact_raw\s*,\s*vis::Stage::kRaw\s*,\s*sampling\s*\}\s*;\s*\})");
    g_check(std::regex_search(std::string("if (plan.contact_bend || diagnostic != 0) { return { &contact_raw, vis::Stage::kRaw, sampling }; }"), bend_raw) &&
                !std::regex_search(std::string("if (plan.contact_bend || diagnostic != 0) { return { &denoised_, vis::Stage::kRaw, sampling }; }"), bend_raw) &&
                !std::regex_search(std::string("if (plan.contact_bend) { return { &contact_raw, vis::Stage::kRaw, sampling }; }"), bend_raw),
            "the raw route includes diagnostics and rejects a different image or a missing diagnostic condition");
    g_check(std::regex_search(march, bend_raw) &&
                nc::Has(march, "if (in_apply) {") && nc::Has(march, "if (!passes->EnsureImage(contact_skip_, block_w, block_h,"),
            "Bend and diagnostic views return the raw contact image and the legacy folded-filter routes remain present");

    const std::string depth_ps = nc::ReadFile(dir + "/hlsl/ao_depth_ps.hlsl");
    g_check(nc::Has(temporal_cs, "const uint slot = g_push.slots2.w;\n  if (slot == kNoSlot) {\n    return 0u;\n  }") &&
                nc::Has(depth_ps, "uint DepthVehicleId(int2 p) {\n  const uint slot = g_push.slots.z;\n  if (slot == 0xFFFFFFFFu) {\n    return 0u;\n  }"),
            "the passes answer \"no vehicle\" for an empty stencil slot (ao_temporal_ps AoVehicleId, ao_depth_ps DepthVehicleId): the history's pass and the depth chain run without the plane");
  }
  g_check(nc::Has(temporal_cs, "bool AoContactHistory() { return (g_push.slots2.z & (1u << 22)) != 0u; }") && nc::Has(temporal_cs, "if (confidence < 1.0f && !AoContactHistory()) {") && nc::Has(temporal_cs, "static const float kClampMargin = 0.08f;") &&
              nc::Has(ao, "kHistoryFlag = 1u << 20;"),
          "the shader's flag mode skips the wide blur and keeps the occlusion's clamp margin (0.08), plane test and weight: the same ghost as the occlusion's");
  // the shafts
  g_check(nc::Has(shafts, "plan.history = !upscaler_running && noise_resolve::ResolveOn(larecomp::settings::mcla_gpu_noise_resolve_no_upscaler.Get(), larecomp::settings::mcla_gpu_noise_resolve_shafts.Get()) && plan.view == 0;") &&
              nc::Has(shafts, "const HostImage* resolved = plan.history ? RecordTemporal(list, plan) : nullptr;\n  return resolved ? resolved : &shaft_;") &&
              shafts.find("pass_timing_->Mark(list, \"after shafts blur\");") < shafts.find("const HostImage* resolved = plan.history") &&
              nc::Has(shafts, "push.sun[2] = keep ? noise_resolve::ShaftsHistoryWeight(hist_frames_) : 0.0f;"),
          "shafts.cpp: the blur's history runs with the switch on, without an upscaler or debug view, and supplies the image for compositing");
  g_check(nc::Has(scene, "shafts_->PrepareComposite(list)") && nc::Has(scene, "shafts_->MergeInput(*shine, input)") &&
              nc::Has(scene, "vol_->Composite(list, merge ? &input : nullptr, merged)") && nc::Has(scene, "shafts_->Composite(list, *shine, merged)") &&
              nc::Has(shafts, "plan.host_samples, shine.slot,") && nc::Has(volume, "parameters.shafts_slot = shafts->slot;") &&
              nc::Has(shafts, "RecordAdd(list, *colour, plan, shine)") && nc::Has(shafts, "push.slots[1] = plan.view == 1 ? sky_.slot : shine.slot;"),
          "the combined atmosphere pass and the separate shafts pass both use the image returned by the temporal resolve");
  g_check(nc::Has(shafts_ps, "const float2 uv = (float2(pixel) + 0.5f) / size + g_push.tint.xy;") && nc::Has(shafts_ps, "const float held = clamp(history, lo - g_push.sun.w, hi + g_push.sun.w);") &&
              nc::Has(shafts_ps, "return float4(lerp(current, held, kept), 0.0f, 0.0f, 0.0f);") && nc::Has(cmake, "larecomp_gpu_host_shader(shafts_temporal_ps ps_6_0)") &&
              nc::Has(host_shaders, "default: return MCLA_GPU_HOST_SHADER_BLOB(shafts_temporal_ps);") && nc::Has(shader_blobs, "#include \"shafts_temporal_ps.hlsl.dxil.h\"") && nc::Has(shader_blobs, "#include \"shafts_temporal_ps.hlsl.spirv.h\""),
          "shafts_temporal_ps reads the history at the sun's shift, clamps it to the 3x3 range and blends at the weight; registered in CMake and host_shaders.h");
  // EnsureImages clears the history's counters when it allocates or releases an image, before RecordTemporal decides. TestShaftsHistoryGate mirrors that decision so
  // the pass never reads an image that has not been drawn into
  const size_t ensure_at = shafts.find("bool SunShafts::EnsureImages(");
  const size_t invalidate_at = shafts.find("if (hist_[0].texture.get() != hist_before[0] || hist_[1].texture.get() != hist_before[1]) {\n    hist_valid_ = false;\n    hist_frames_ = 0;\n  }");
  const size_t record_at = shafts.find("const HostImage* SunShafts::RecordTemporal(");
  g_check(nc::Has(shafts, "const plume::RenderTexture* hist_before[2] = {hist_[0].texture.get(), hist_[1].texture.get()};") && ensure_at != std::string::npos && invalidate_at != std::string::npos &&
              record_at != std::string::npos && ensure_at < invalidate_at && invalidate_at < record_at &&
              nc::Has(shafts, "const bool keep = hist_valid_ && hist_frame_ + 1 == frame_ && hist_pause_ == pause &&\n"
                              "                    hist_legacy_steps_ == plan.legacy_steps && std::isfinite(shift_u) && std::isfinite(shift_v) &&\n"
                              "                    noise_resolve::ShaftsKeepsHistory(shift_u, shift_v, aspect) && history_in.layout != plume::RenderTextureLayout::UNKNOWN;") &&
              nc::Has(shafts, "hist_legacy_steps_ = plan.legacy_steps;") &&
              nc::Has(shafts, "push.sun[2] = keep ? noise_resolve::ShaftsHistoryWeight(hist_frames_) : 0.0f;") && nc::Has(shafts, "hist_frames_ = keep ? std::min(hist_frames_ + 1u, 64u) : 1u;"),
          "shafts.cpp (review F1): EnsureImages compares the history images' textures before and after making them and clears the history's counters; RecordTemporal's gate is the twin's and never reads an image that has no layout yet");
  // the cone
  g_check(nc::Has(cone, "const bool resolve_history = denoise_passes > 0 && (one_ray || !info.upscaler) && noise_resolve::ResolveOn(larecomp::settings::mcla_gpu_noise_resolve_no_upscaler.Get(), larecomp::settings::mcla_gpu_noise_resolve_cone.Get()) && EnsureStableImages(history.width, history.height);") &&
              nc::Has(cone, "const uint32_t pattern_phase = (v2_paint || one_ray || noise_resolve::Varies(info.upscaler, resolve_history)) ? info.pattern_phase : 0u;") &&
              nc::Has(selfrefl, "info.pattern_phase = uint32_t(scene_noise::NoiseIndex(frame_) & 1023u);"),
          "the cone advances for V2 paint, one ray, an upscaler or legacy history. One-ray paint can keep its legacy history while an upscaler runs");
  // The three histories' images stay over the frames a temporal upscaler takes (HistoryLifetime, asked once a frame in the place that makes the images), and what they hold is stale across the gap
  g_check(nc::Has(ao, "plan.contact_history_gap = contact && !plan.contact_bend && upscaler_running && noise_resolve::ResolveOn(larecomp::settings::mcla_gpu_noise_resolve_no_upscaler.Get(), larecomp::settings::mcla_gpu_noise_resolve_contact.Get()) &&\n                             larecomp::settings::mcla_gpu_ao_history.Get() >= 2 &&") &&
              nc::Has(ao, "plan.contact_history_keep = ContactHistoryKeep(plan);") && nc::Has(ao, "} else if (!plan.contact_history_keep) {") &&
              nc::Has(ao, "return contact_life_.Frame(plan.contact_history && plan.apply, plan.contact_history_gap && plan.apply, held, size_ok) == noise_resolve::HistoryImages::kKeep;") &&
              nc::Has(ao, "} else if (h.frame + 1 != frame_) {") && nc::Has(ao_h, "noise_resolve::HistoryLifetime contact_life_;"),
          "ao.cpp: the contact history's images are kept over an upscaler's frames (the gap rule `h.frame + 1 != frame_` says they are stale) and given back by the lifetime rule");
  g_check(nc::Has(shafts, "plan.history_gap = upscaler_running && noise_resolve::ResolveOn(larecomp::settings::mcla_gpu_noise_resolve_no_upscaler.Get(), larecomp::settings::mcla_gpu_noise_resolve_shafts.Get()) && plan.view == 0;") &&
              nc::Has(shafts, "const noise_resolve::HistoryImages hist_keep = hist_life_.Frame(plan.history, plan.history_gap, hist_held, hist_size_ok);") && nc::Has(shafts, "} else if (hist_held && hist_keep != noise_resolve::HistoryImages::kKeep) {") &&
              nc::Has(shafts, "hist_valid_ && hist_frame_ + 1 == frame_"),
          "shafts.cpp: the history's images are kept over an upscaler's frames (hist_frame_ + 1 == frame_ says they are stale) and given back by the lifetime rule");
  g_check(nc::Has(cone, "const bool stable_gap = !v2_paint && car_rt_refl::DenoisePassCount(int(larecomp::settings::mcla_gpu_car_selfrefl_rt_denoise.Get()), tan_half) > 0 && info.upscaler && noise_resolve::ResolveOn(larecomp::settings::mcla_gpu_noise_resolve_no_upscaler.Get(), larecomp::settings::mcla_gpu_noise_resolve_cone.Get());") &&
              nc::Has(cone, "int denoise_passes = car_rt_refl::DenoisePassesFor(raw, int(larecomp::settings::mcla_gpu_car_selfrefl_rt_denoise.Get()), tan_half);") &&
              nc::Has(cone, "const bool v2_enabled = !info.raw && RtDenoise::V2Enabled();") && nc::Has(cone, "if (v2_paint) denoise_passes = 0;"),
          "V2 paint bypasses legacy history and denoise. DLSS Ray Reconstruction keeps legacy history images using the setting's own pass count");
  g_check(nc::Has(cone, "const noise_resolve::HistoryImages stable_keep = stable_life_.Frame(resolve_history, stable_gap, stable_held, stable_size_ok);") &&
              nc::Has(cone, "if (!resolve_history && stable_held && stable_keep != noise_resolve::HistoryImages::kKeep) {") &&
              nc::Has(cone, "const bool have_last = (!one_ray || !info.reset_history) && stable_valid_ && stable_resolve_paint_ == resolve_paint && stable_one_ray_ == one_ray &&") &&
              nc::Has(cone, "stable_exp_bias_ == info.exp_bias && stable_frame_ + 1 == info.frame &&") &&
              nc::Has(cone, "stable_resolve_paint_ = resolve_paint;\n      stable_one_ray_ = one_ray;"),
          "the lifetime rule keeps inactive cone images across upscaler gaps; reuse requires consecutive frames in the same paint mode and respects one-ray resets");
  g_check(nc::Has(cone, "DispatchDenoise(list, denoise, history.slot, finished, stable_set_[out], 2, history.width, history.height, float(info.tan_y), length, tan_half,\n                      stable_regions, false, keep, stable_[stable_index_].slot, one_ray);") &&
              nc::Has(denoise, "if (g_push.slots.w == 2u)") && nc::Has(denoise, "static const float kTemporalMargin = 0.05;") && nc::Has(denoise, "const float4 last = g_textures[BindlessTexture2DIndex(uint(g_push.image.w + 0.5))].Load(int3(centre, 0));") &&
              nc::Has(denoise, "before.weight = clamp(before.weight, lo.weight - kTemporalMargin, hi.weight + kTemporalMargin);") &&
              nc::Has(cone, "const HostImage& result = result_in_stable_ ? stable_[stable_index_] : (result_in_scratch_ ? scratch_ : image_);"),
          "the denoise shader's third pass averages the finished image with the last result (slot in image.w), clamped to its 3x3 neighbourhood; the paint reads the history's image");
  g_check(std::fabs(double(nr::kConeClampMargin) - 0.05) < 1e-9 && std::fabs(double(nr::kShaftsClampMargin) - 0.02) < 1e-9 && std::fabs(double(nr::kConeStaleFrom) - 0.02) < 1e-9 && std::fabs(double(nr::kConeStaleTo) - 0.05) < 1e-9 &&
              std::fabs(double(nr::kShaftsStaleFrom) - 0.02) < 1e-9 && std::fabs(double(nr::kShaftsStaleTo) - 0.05) < 1e-9 && nc::Has(denoise, "static const float kStaleFrom = 0.02;") && nc::Has(denoise, "static const float kStaleTo = 0.05;") &&
              nc::Has(denoise, "const float outside = max(max(abs(raw.weight - before.weight), abs(raw.hidden - before.hidden)),") &&
              nc::Has(denoise, "(1.0 - smoothstep(kStaleFrom, kStaleTo, oneRay ? outside : stale))") && nc::Has(shafts_ps, "smoothstep(g_push.tint.z, g_push.tint.w, abs(history - current))") &&
              nc::Has(shafts, "push.tint[2] = noise_resolve::kShaftsStaleFrom;") && nc::Has(shafts, "push.tint[3] = noise_resolve::kShaftsStaleTo;"),
          "the shaders' margins and stale ranges are noise_resolve.h's (clamp 0.05, stale 0.02 to 0.05 for the cone; clamp 0.02, stale 0.02 to 0.05 for the shafts)");
  // the jitter
  g_check(nc::Has(temporal, "scene_noise::Active() ? scene_noise::NoiseIndex(jitter_index_) % frame_.phase_count : jitter_index_ % frame_.phase_count") && !nc::Has(temporal, "scene_noise::Index(jitter_index_)"),
          "temporal.cpp: the upscaler's jitter takes the noise index (the scene's number plus the frames it has been held): a pinned still walks the whole sequence");
  // what is NOT changed: the shadow filter keeps its fixed turn (shadow_filter_resolve_test.cpp has the numbers)
  const std::string sf = nc::ReadFile(dir + "/shadow_filter.h");
  g_check(nc::Has(sf, "constants.noise_frame = temporal_frame_valid ? static_cast<float>(frame & 1023u) : 0.0f;"), "the shadow filter's disk keeps its fixed turn without an upscaler (shadow_filter_resolve_test.cpp: why)");
}

}  // namespace

int main(int argc, char** argv) {
  std::string dir = nc::DirOf(__FILE__);
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--print") {
      g_check.print = true;
    } else {
      dir = a;
    }
  }
  TestVariation();
  TestContact("contact march (thin occluder: a binary stipple)", MarchVisibility, MarchTruth);
  TestContact("contact march (soft edge)", SoftVisibility, SoftTruth);
  TestContact("traced sun ray", SunVisibility, SunTruth);
  TestContactGhost();
  TestContactHistoryPlan();
  TestShafts();
  TestShaftsHistoryGate();
  TestCone();
  TestFastMotion();
  TestJitter();
  TestLifetime();
  TestMemory();
  TestSources(dir);
  std::printf("\n%d checks, %d failed\n", g_check.total, g_check.fails);
  return g_check.fails == 0 ? 0 : 1;
}
