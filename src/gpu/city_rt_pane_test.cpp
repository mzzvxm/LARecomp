// The player's windows and the city's sun trace: hlsl/city_rt_pane.hlsli (the decision, its box test, the surface's position and the primary ray's direction) compiled as C++ and run over the known
// answers of city_rt_pane_cases.h with a stub for the ray; the host's half of the rule (the car's own box from its parts, whether the camera is outside it, the words the push block carries it in)
// held against city_rt_pane_rules.h; that the numbers are the glass reflection pass's; and that the shader and the host are wired to it. The same text runs as a compute shader on the D3D12
// software adapter in city_rt_pane_warp_test.cpp.
//
//   build: cmake --build <dir> --target larecomp_city_rt_pane_test, then run src/gpu/larecomp_city_rt_pane_test [<src/gpu dir>] (exit 0 = passed).

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "hlsl_cpp_shim.h"

namespace hlsl_shim {
#define CAR_RT_FLAG_SEE_THROUGH 0x400
#include "hlsl/city_rt_pane.hlsli"

// The ray's stand-in: what the decision asks it (the direction, the start, the reach) is checked against what the case says it must be, and the answer is the case's.
struct Stub {
  int calls = 0;
  int bad = 0;  // bit 0: the direction is not the pixel's, bit 1: the start is not kPaneTMin, bit 2: the reach is not the depth's
  float want_direction[3] = {};
  float want_reach = 0.0f;
  bool hit = false;
  float hit_t = 0.0f;
  uint32_t flags = 0;
};
inline Stub g_stub;

PaneHit PaneCast(float3 direction, float tmin, float tmax) {
  ++g_stub.calls;
  if (std::fabs(direction.x - g_stub.want_direction[0]) > 2e-5f || std::fabs(direction.y - g_stub.want_direction[1]) > 2e-5f || std::fabs(direction.z - g_stub.want_direction[2]) > 2e-5f) g_stub.bad |= 1;
  if (tmin != kPaneTMin) g_stub.bad |= 2;
  if (std::fabs(tmax - g_stub.want_reach) > 1e-4f * std::max(1.0f, g_stub.want_reach)) g_stub.bad |= 4;
  PaneHit found;
  found.hit = g_stub.hit;
  found.t = g_stub.hit_t;
  found.flags = g_stub.flags;
  return found;
}
}  // namespace hlsl_shim

#include "car_glass_rules.h"
#include "car_rt_scene_rules.h"
#include "city_rt_pane_cases.h"
#include "city_rt_pane_rules.h"
#include "city_rt_shadow_rules.h"

namespace pane = mcla::gpu::city_rt_pane;
namespace cases = city_rt_pane_cases;

namespace {

int g_checks = 0;
int g_failed = 0;
void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what.c_str());
  }
}

std::string ReadAll(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
bool Has(const std::string& text, const std::string& what) { return text.find(what) != std::string::npos; }

// The number a shader file declares: `static const float name = value;` or `#define name value`.
double Declared(const std::string& text, const std::string& name) {
  size_t at = text.find(" " + name + " = ");
  size_t skip = 4 + name.size();
  if (at == std::string::npos) {
    at = text.find("#define " + name + " ");
    skip = 9 + name.size();
  }
  if (at == std::string::npos) return std::nan("");
  return std::strtod(text.c_str() + at + skip, nullptr);
}

// The shader's frame from the words the host packs.
hlsl_shim::PaneFrame Unpack(const pane::PushWords& words) {
  using namespace hlsl_shim;
  return PaneFrameFromWords(float4(words.centre_half_x[0], words.centre_half_x[1], words.centre_half_x[2], words.centre_half_x[3]), uint4(words.words[0], words.words[1], words.words[2], words.words[3]));
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------- the cases
void TestCases() {
  using namespace hlsl_shim;
  for (const auto& c : cases::kCases) {
    const cases::Prepared in = cases::Prepare(c);
    Check(pane::CabinFrameUsable(in.frame) == c.usable, std::string("the host's rule on the box agrees with the case: ") + c.name);
    g_stub = Stub();
    for (int k = 0; k < 3; ++k) g_stub.want_direction[k] = in.want_direction[k];
    g_stub.want_reach = in.want_reach;
    g_stub.hit = in.hit;
    g_stub.hit_t = in.hit_t;
    g_stub.flags = in.hit_flags;
    const bool answer = PaneSeenThrough(c.usable, Unpack(in.words), float2(in.pixel[0], in.pixel[1]), float2(cases::kWidth, cases::kHeight), float2(cases::kJitterX, cases::kJitterY),
                                        float2(cases::kTanX, cases::kTanY), in.t);
    Check(answer == c.expected, std::string("PaneSeenThrough: ") + c.name + (c.expected ? " is not traced" : " is traced"));
    Check((g_stub.calls > 0) == c.casts && g_stub.calls <= 1, std::string("the ray is cast only for a pixel in the box (once): ") + c.name);
    Check(g_stub.bad == 0, std::string("the ray the decision casts is the pixel's, from kPaneTMin, as far as the reach: ") + c.name + " (" + std::to_string(g_stub.bad) + ")");
    // the surface the decision tests is the pixel's position at its depth: it agrees with the independent one
    const float3 p = PaneViewPoint(float2(in.pixel[0], in.pixel[1]), float2(cases::kWidth, cases::kHeight), float2(cases::kJitterX, cases::kJitterY), float2(cases::kTanX, cases::kTanY), in.t);
    Check(std::fabs(p.x - in.surface[0]) < 1e-4f && std::fabs(p.y - in.surface[1]) < 1e-4f && std::fabs(p.z - in.surface[2]) < 1e-4f, std::string("the pixel's surface in view space: ") + c.name);
  }
  for (const auto& r : cases::kReaches) {
    Check(std::fabs(PaneReach(r.t) - r.reach) < 1e-4f * std::max(1.0f, r.t), "PaneReach(" + std::to_string(r.t) + ") is " + std::to_string(r.reach));
    Check(PaneReach(r.t) - r.t >= kPaneSlack, "the ray reaches the slack beyond the depth");
  }
  // the rule off casts nothing and traces everything
  {
    g_stub = Stub();
    g_stub.hit = true;
    g_stub.hit_t = 1.0f;
    g_stub.flags = 0x400u;
    const cases::Prepared in = cases::Prepare(cases::kCases[0]);
    Check(!PaneSeenThrough(false, Unpack(in.words), float2(in.pixel[0], in.pixel[1]), float2(cases::kWidth, cases::kHeight), float2(cases::kJitterX, cases::kJitterY),
                           float2(cases::kTanX, cases::kTanY), in.t) && g_stub.calls == 0,
          "with the rule off nothing is cast and the pixel is traced");
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------- the box
void TestFrameTwin() {
  using namespace hlsl_shim;
  Check(std::fabs(kPaneTMin - pane::kTMin) == 0.0f && pane::kTMin == mcla::gpu::car_glass::kPrimaryTMin, "kPaneTMin is the header's, and the glass reflection pass's");
  Check(std::fabs(kPaneSlack - pane::kSlack) == 0.0f, "kPaneSlack is the header's");
  Check(std::fabs(kPaneSlackRel - pane::kSlackRel) == 0.0f, "kPaneSlackRel is the header's");
  Check(std::fabs(kPaneBoxPad - pane::kBoxPad) == 0.0f, "kPaneBoxPad is the header's");
  std::mt19937 rng(7);
  std::uniform_real_distribution<float> depth(0.2f, 400.0f), coordinate(-6.0f, 6.0f), angle(-180.0f, 180.0f), tilt(-30.0f, 30.0f), size(0.2f, 2.5f);
  int reach_disagreements = 0, box_disagreements = 0, tested = 0;
  for (int i = 0; i < 20000; ++i) {
    const float t = depth(rng);
    if (std::fabs(PaneReach(t) - pane::Reach(t)) > 1e-4f * std::max(1.0f, t)) ++reach_disagreements;
    const cases::Box box = {{coordinate(rng), coordinate(rng), coordinate(rng)}, {size(rng), size(rng), size(rng)}, angle(rng), tilt(rng), tilt(rng)};
    const pane::Frame frame = cases::FrameOf(box);
    const pane::PushWords words = pane::Pack(frame);
    const PaneFrame unpacked = Unpack(words);
    const float p[3] = {coordinate(rng), coordinate(rng), coordinate(rng)};
    // the margin of the point from the box's padded faces: where it is within a few millimetres the packed rotation may tip it over, which is not a disagreement
    float margin = 1e9f;
    for (int a = 0; a < 3; ++a) {
      float local = 0.0f;
      for (int r = 0; r < 3; ++r) local += frame.axes[a][r] * (p[r] - frame.centre[r]);
      margin = std::min(margin, std::fabs(frame.half[a] + pane::kBoxPad - std::fabs(local)));
    }
    if (margin < 5e-3f) continue;
    ++tested;
    const bool twin = pane::Inside(p, frame, pane::kBoxPad);
    const bool shader = PaneInFrame(float3(p[0], p[1], p[2]), unpacked);
    if (twin != shader) ++box_disagreements;
  }
  Check(reach_disagreements == 0, "the shader's reach agrees with the header's on 20000 random depths (" + std::to_string(reach_disagreements) + " differ)");
  Check(tested > 15000 && box_disagreements == 0, "the shader's box test, through the packed words, agrees with the header's on " + std::to_string(tested) + " random boxes and points (" + std::to_string(box_disagreements) + " differ)");
}

// The packed frame is the frame: the box's axes, turned into view space by the packed rotation, come back as the unit vectors, and the centre and sizes are the same.
void TestPack() {
  using namespace hlsl_shim;
  std::mt19937 rng(11);
  std::uniform_real_distribution<float> coordinate(-9.0f, 9.0f), angle(-180.0f, 180.0f), tilt(-40.0f, 40.0f), size(0.2f, 2.5f);
  int bad = 0;
  for (int i = 0; i < 4000; ++i) {
    const cases::Box box = {{coordinate(rng), coordinate(rng), coordinate(rng)}, {size(rng), size(rng), size(rng)}, angle(rng), tilt(rng), tilt(rng)};
    const pane::Frame frame = cases::FrameOf(box);
    const PaneFrame unpacked = Unpack(pane::Pack(frame));
    bool ok = unpacked.centre.x == frame.centre[0] && unpacked.centre.y == frame.centre[1] && unpacked.centre.z == frame.centre[2] && unpacked.half_size.x == frame.half[0] &&
              unpacked.half_size.y == frame.half[1] && unpacked.half_size.z == frame.half[2];
    for (int a = 0; a < 3; ++a) {
      const float3 point(frame.centre[0] + 3.0f * frame.axes[a][0], frame.centre[1] + 3.0f * frame.axes[a][1], frame.centre[2] + 3.0f * frame.axes[a][2]);
      const float3 local = PaneToCar(unpacked, point);
      const float want[3] = {a == 0 ? 3.0f : 0.0f, a == 1 ? 3.0f : 0.0f, a == 2 ? 3.0f : 0.0f};
      ok = ok && std::fabs(local.x - want[0]) < 2e-3f && std::fabs(local.y - want[1]) < 2e-3f && std::fabs(local.z - want[2]) < 2e-3f;
    }
    if (!ok) ++bad;
  }
  Check(bad == 0, "the packed frame turns the box's axes back to the unit vectors, within 2 mm at 3 m (" + std::to_string(bad) + " of 4000 do not)");
  // the host's push: the words where the rule is on, zeros where it is not
  float centre_half_x[4];
  uint32_t words[4];
  const pane::Frame ahead = cases::FrameOf(cases::kYaw45);
  const uint32_t kFlag = 0x200000u;
  Check(pane::FillPush(true, ahead, centre_half_x, words, kFlag) == kFlag, "a car ahead, turned, the rule switched on: the push is filled and the flag comes back");
  const pane::PushWords packed = pane::Pack(ahead);
  bool same = true;
  for (int k = 0; k < 4; ++k) same = same && centre_half_x[k] == packed.centre_half_x[k] && words[k] == packed.words[k];
  Check(same && centre_half_x[0] == ahead.centre[0] && centre_half_x[1] == ahead.centre[1] && centre_half_x[2] == ahead.centre[2] && centre_half_x[3] == ahead.half[0] &&
            words[0] == std::bit_cast<uint32_t>(ahead.half[1]) && words[1] == std::bit_cast<uint32_t>(ahead.half[2]),
        "the push holds the centre, the first half size, the other two half sizes as bits and the rotation: in that order, not the maximum and not the minimum");
  const pane::Frame cockpit = cases::FrameOf(cases::kCockpit);
  const auto seeded = [&](const pane::Frame& frame, bool enabled) {
    const float seeds[4] = {9.0f, 9.0f, 9.0f, 9.0f};
    std::copy(std::begin(seeds), std::end(seeds), centre_half_x);
    words[0] = words[1] = words[2] = words[3] = 7u;
    const uint32_t flag = pane::FillPush(enabled, frame, centre_half_x, words, kFlag);
    bool zero = true;
    for (int k = 0; k < 4; ++k) zero = zero && centre_half_x[k] == 0.0f && words[k] == 0u;
    return std::make_pair(flag, zero);
  };
  Check(seeded(cockpit, true) == std::make_pair(0u, true), "the camera inside the car: no flag, and the words are zero");
  Check(seeded(ahead, false) == std::make_pair(0u, true), "the rule switched off (the hidden setting): no flag, and the words are zero, whatever the frame");
  pane::Frame unfinished = ahead;
  unfinished.complete = false;
  Check(seeded(unfinished, true) == std::make_pair(0u, true), "a frame with a part that has no mesh box: no flag, and the words are zero");
  Check(seeded(pane::Frame{}, true) == std::make_pair(0u, true), "no frame: no flag, and the words are zero");
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------- the frame of the car
// A part placed by a rotation about the view's up axis (yaw, degrees) and a translation.
pane::Part PartAt(const float lo[3], const float hi[3], float yaw_degrees, const float at[3], bool tyre) {
  pane::Part part;
  const double a = yaw_degrees * 3.14159265358979323846 / 180.0;
  const float c = float(std::cos(a)), s = float(std::sin(a));
  const float r[3][3] = {{c, 0, s}, {0, 1, 0}, {-s, 0, c}};
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) part.transform[i][j] = r[i][j];
    part.transform[i][3] = at[i];
  }
  for (int i = 0; i < 3; ++i) {
    part.lo[i] = lo[i];
    part.hi[i] = hi[i];
  }
  part.has_bounds = true;
  part.tyre = tyre;
  return part;
}

// The corners of the view-aligned box that holds the frame's box: what the car's box was before it took the car's own axes.
void ViewBoxOf(const pane::Frame& frame, float lo[3], float hi[3]) {
  for (int a = 0; a < 3; ++a) {
    float reach = 0.0f;
    for (int i = 0; i < 3; ++i) reach += std::fabs(frame.axes[i][a]) * frame.half[i];
    lo[a] = frame.centre[a] - reach;
    hi[a] = frame.centre[a] + reach;
  }
}

void TestMakeFrame() {
  // a car turned 45 degrees: the body's box, a glass part inside it, four wheels turned by the steering and spin, one more tyre much larger than the body (a part that is no body)
  const float body_lo[3] = {-0.9f, -0.7f, -2.25f}, body_hi[3] = {0.9f, 0.7f, 2.25f};
  const float glass_lo[3] = {-0.8f, 0.1f, -1.0f}, glass_hi[3] = {0.8f, 0.7f, 0.9f};
  const float wheel_lo[3] = {-0.15f, -0.35f, -0.35f}, wheel_hi[3] = {0.15f, 0.35f, 0.35f};
  const float at[3] = {0.4f, 0.1f, 7.5f};
  pane::Part parts[8];
  parts[0] = PartAt(body_lo, body_hi, 45.0f, at, false);
  parts[1] = PartAt(glass_lo, glass_hi, 45.0f, at, false);
  const double a = 45.0 * 3.14159265358979323846 / 180.0;
  const float axis_x[3] = {float(std::cos(a)), 0.0f, float(-std::sin(a))}, axis_z[3] = {float(std::sin(a)), 0.0f, float(std::cos(a))};
  int n = 2;
  for (int side = -1; side <= 1; side += 2) {
    for (int end = -1; end <= 1; end += 2) {
      const float place[3] = {at[0] + axis_x[0] * 0.65f * side + axis_z[0] * 1.4f * end, at[1] - 0.35f, at[2] + axis_x[2] * 0.65f * side + axis_z[2] * 1.4f * end};
      parts[n++] = PartAt(wheel_lo, wheel_hi, 45.0f + (end > 0 ? 12.0f : 0.0f), place, true);
    }
  }
  const float big_lo[3] = {-3.0f, -3.0f, -3.0f}, big_hi[3] = {3.0f, 3.0f, 3.0f};
  parts[n++] = PartAt(big_lo, big_hi, 0.0f, at, true);
  parts[n++] = PartAt(glass_lo, glass_hi, 45.0f, at, false);
  pane::Frame frame = pane::MakeFrame(parts, size_t(n));
  // the oversized tyre widens the box (it is a part of the car) but does not give it its axes: take it away to test the body's box on its own
  Check(frame.valid && frame.complete, "the car's frame is made from its parts");
  Check(std::fabs(frame.axes[0][0] - axis_x[0]) < 1e-4f && std::fabs(frame.axes[0][2] - axis_x[2]) < 1e-4f && std::fabs(frame.axes[2][0] - axis_z[0]) < 1e-4f && std::fabs(frame.axes[2][2] - axis_z[2]) < 1e-4f,
        "the body's axes are the largest part's that is no tyre (not the oversized tyre's, which is turned the other way)");
  const pane::Frame own = pane::MakeFrame(parts, 6);
  Check(own.valid && own.complete && std::fabs(own.half[0] - 0.9f) < 2e-3f && std::fabs(own.half[1] - 0.7f) < 2e-3f && std::fabs(own.half[2] - 2.25f) < 2e-3f, "the body, glass and wheels give the body's box: 0.9 x 0.7 x 2.25 half sizes");
  Check(std::fabs(own.centre[0] - at[0]) < 2e-3f && std::fabs(own.centre[1] - at[1]) < 2e-3f && std::fabs(own.centre[2] - at[2]) < 2e-3f, "... centred on the body");
  // the box is tight: a point 0.3 m beyond the long side is outside, though inside the view-aligned box
  float lo[3], hi[3];
  ViewBoxOf(own, lo, hi);
  const float beside[3] = {at[0] + axis_x[0] * 1.2f + axis_z[0] * 0.5f, at[1] + 0.2f, at[2] + axis_x[2] * 1.2f + axis_z[2] * 0.5f};
  Check(beside[0] >= lo[0] && beside[0] <= hi[0] && beside[2] >= lo[2] && beside[2] <= hi[2], "(the point 0.3 m beside the long side lies in the view-aligned box of the turned car)");
  Check(!pane::Inside(beside, own, pane::kBoxPad), "the point 0.3 m beside the long side of the turned car is outside its own box");
  Check(hi[0] - lo[0] > 2.0f * own.half[0] + 2.0f, "(the view-aligned box of the turned car is 2 m wider than the car)");
  const float inside[3] = {at[0], at[1] + 0.2f, at[2]};
  Check(pane::Inside(inside, own, 0.0f), "the car's middle is inside");
  // a wheel that sticks out of the body widens the box
  const float far_wheel[3] = {at[0] + axis_x[0] * 1.3f, at[1] - 0.35f, at[2] + axis_x[2] * 1.3f};
  pane::Part wide[3] = {parts[0], PartAt(wheel_lo, wheel_hi, 45.0f, far_wheel, true), parts[1]};
  const pane::Frame widened = pane::MakeFrame(wide, 3);
  Check(widened.valid && std::fabs(widened.half[0] - (0.5f * (1.3f + 0.15f + 0.9f))) < 3e-3f, "a wheel 0.55 m outside the body's side widens the box on that side");
  // a part with no mesh bounds: the box is not complete
  pane::Part unknown = PartAt(body_lo, body_hi, 45.0f, at, false);
  unknown.has_bounds = false;
  const pane::Part unknown_of_body = unknown;
  // a car with no tyre at all, and one whose only parts are tyres
  Check(pane::MakeFrame(parts, 2).valid, "a car of a body and a glass part has a frame");
  // no part but tyres (the body's draws are not listed): no frame, whatever the steered wheels' axes are; the rule is off
  Check(!pane::MakeFrame(&parts[2], 1).valid && !pane::MakeFrame(&parts[2], 4).valid && !pane::CabinFrameUsable(pane::MakeFrame(&parts[2], 4)), "a car of tyres alone has no frame");
  pane::Part tyres_and_unknown[5] = {parts[2], parts[3], parts[4], parts[5], unknown_of_body};
  Check(!pane::MakeFrame(tyres_and_unknown, 5).valid, "... nor do tyres and a part with no mesh box");
  // the body's axes are the largest part's, by what the part measures in the view (its mesh box and its transform's scale), whatever order the parts come in
  {
    const float scoop_lo[3] = {-0.2f, -0.05f, -0.3f}, scoop_hi[3] = {0.2f, 0.05f, 0.3f};
    const float side_lo[3] = {-0.3f, -0.4f, -1.5f}, side_hi[3] = {0.3f, 0.4f, 1.5f};
    const float spot[3] = {at[0], at[1] + 0.5f, at[2]};
    const pane::Part scoop = PartAt(scoop_lo, scoop_hi, 45.0f + 12.0f, spot, false);   // small, turned 12 degrees against the body
    const pane::Part side = PartAt(side_lo, side_hi, 45.0f - 20.0f, spot, false);      // middle sized, turned the other way
    const pane::Part order[3][4] = {{scoop, parts[0], side, parts[1]}, {side, scoop, parts[0], parts[1]}, {parts[1], side, scoop, parts[0]}};
    for (int i = 0; i < 3; ++i) {
      const pane::Frame mixed = pane::MakeFrame(order[i], 4);
      Check(mixed.valid && std::fabs(mixed.axes[0][0] - axis_x[0]) < 1e-4f && std::fabs(mixed.axes[0][2] - axis_x[2]) < 1e-4f && std::fabs(mixed.axes[2][0] - axis_z[0]) < 1e-4f,
            "the axes are the body's, the largest part's, whether a small part comes first, a middle sized one, or the body (order " + std::to_string(i) + ")");
    }
    // a mod part whose mesh box is big but whose transform shrinks it, and one whose box is small and is scaled up
    pane::Part shrunk = PartAt(big_lo, big_hi, 0.0f, at, false);
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 3; ++c) shrunk.transform[r][c] *= 0.1f;
    }
    pane::Part pair[2] = {shrunk, parts[0]};
    const pane::Frame by_scale = pane::MakeFrame(pair, 2);
    Check(by_scale.valid && std::fabs(by_scale.axes[0][0] - axis_x[0]) < 1e-4f && std::fabs(by_scale.axes[0][2] - axis_x[2]) < 1e-4f,
          "a part with a large mesh box that its transform shrinks to a tenth is smaller than the body: the body's axes");
    pane::Part grown = PartAt(scoop_lo, scoop_hi, 0.0f, at, false);
    for (int r = 0; r < 3; ++r) {
      for (int c = 0; c < 3; ++c) grown.transform[r][c] *= 40.0f;
    }
    pane::Part other_pair[2] = {parts[0], grown};
    const pane::Frame grown_frame = pane::MakeFrame(other_pair, 2);
    Check(grown_frame.valid && std::fabs(grown_frame.axes[0][0] - 1.0f) < 1e-4f, "a part with a small mesh box that its transform grows 40 times is the larger one, by what it measures in the view: its axes");
  }
  pane::Part with_unknown[3] = {parts[0], unknown, parts[1]};
  const pane::Frame partial = pane::MakeFrame(with_unknown, 3);
  Check(partial.valid && !partial.complete && !pane::CabinFrameUsable(partial), "a part without bounds makes the frame incomplete and the rule off");
  // ... and its origin is in the box that is made (the box holds the part's origin alone where the mesh's box is not known)
  pane::Part unknown_far = unknown;
  for (int r = 0; r < 3; ++r) unknown_far.transform[r][3] = at[r] + axis_z[r] * 6.0f;
  pane::Part with_far[3] = {parts[0], unknown_far, parts[1]};
  const pane::Frame stretched = pane::MakeFrame(with_far, 3);
  Check(stretched.valid && !stretched.complete && std::fabs(stretched.half[2] - 0.5f * (6.0f + 2.25f)) < 3e-3f, "the origin of a part without bounds is in the box");
  Check(!pane::MakeFrame(&unknown, 1).valid && !pane::MakeFrame(nullptr, 0).valid, "no part with bounds: no frame");
  // a transform that is a reflection (a mirrored view space): the same box
  pane::Part mirrored = PartAt(body_lo, body_hi, 45.0f, at, false);
  for (int i = 0; i < 3; ++i) mirrored.transform[i][2] = -mirrored.transform[i][2];
  const pane::Frame reflected = pane::MakeFrame(&mirrored, 1);
  Check(reflected.valid && std::fabs(reflected.half[0] - 0.9f) < 2e-3f && std::fabs(reflected.half[2] - 2.25f) < 2e-3f, "a mirrored transform gives the same half sizes");
  float det = 0.0f;
  det = reflected.axes[0][0] * (reflected.axes[1][1] * reflected.axes[2][2] - reflected.axes[1][2] * reflected.axes[2][1]) -
        reflected.axes[0][1] * (reflected.axes[1][0] * reflected.axes[2][2] - reflected.axes[1][2] * reflected.axes[2][0]) +
        reflected.axes[0][2] * (reflected.axes[1][0] * reflected.axes[2][1] - reflected.axes[1][1] * reflected.axes[2][0]);
  Check(det > 0.999f, "... and the three axes are a right-handed set (a rotation, so that it packs as a quaternion)");
  // a transform with no direction in its first column: no frame
  pane::Part flat = PartAt(body_lo, body_hi, 45.0f, at, false);
  for (int i = 0; i < 3; ++i) flat.transform[i][0] = 0.0f;
  Check(!pane::MakeFrame(&flat, 1).valid, "a body transform that is not a rotation gives no frame");
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------- the camera
void TestCamera() {
  const pane::Frame car = cases::FrameOf(cases::kAligned);
  Check(pane::CabinFrameUsable(car), "a car 5 m ahead is outside the camera: the rule is on");
  Check(!pane::CabinFrameUsable(pane::Frame{}), "no box, no rule");
  pane::Frame unmarked = car;
  unmarked.valid = false;
  Check(!pane::CabinFrameUsable(unmarked), "a frame that is not marked valid is no box, whatever it holds");
  Check(!pane::CabinFrameUsable(cases::FrameOf(cases::kCockpit)), "the camera inside the box (the cockpit): no rule");
  pane::Frame partial = car;
  partial.complete = false;
  Check(!pane::CabinFrameUsable(partial), "a box that is not complete (a part without bounds) is no box");
  // the camera is strictly outside: a hair beyond the near face turns the rule on, a hair inside turns it off
  cases::Box edge = cases::kAligned;
  edge.centre[2] = 2.25f + 0.001f;  // the near face is 1 mm in front of the camera
  Check(pane::CabinFrameUsable(cases::FrameOf(edge)), "the camera 1 mm outside the box's near face: the rule is on (no margin)");
  edge.centre[2] = 2.25f - 0.001f;
  Check(!pane::CabinFrameUsable(cases::FrameOf(edge)), "the camera 1 mm inside the box: the rule is off");
  cases::Box behind = cases::kAligned;
  behind.centre[2] = -7.25f;
  Check(pane::CabinFrameUsable(cases::FrameOf(behind)), "a car behind the camera (the mirror's view) is outside it");
  // a camera beside a turned car: outside its box, inside the view-aligned box that holds it
  for (const float yaw : {30.0f, 45.0f}) {
    cases::Box turned = {{2.2f, 0.0f, 0.5f}, {0.9f, 0.7f, 2.25f}, yaw, 0.0f, 0.0f};
    if (yaw == 30.0f) turned.centre[0] = 1.5f;
    const pane::Frame frame = cases::FrameOf(turned);
    float lo[3], hi[3];
    ViewBoxOf(frame, lo, hi);
    const bool in_aligned = lo[0] <= 0.0f && hi[0] >= 0.0f && lo[1] <= 0.0f && hi[1] >= 0.0f && lo[2] <= 0.0f && hi[2] >= 0.0f;
    const float origin[3] = {0.0f, 0.0f, 0.0f};
    Check(in_aligned && !pane::Inside(origin, frame, 0.0f), "a camera beside a car turned " + std::to_string(int(yaw)) + " degrees is in the view-aligned box and outside the car's own");
    Check(pane::CabinFrameUsable(frame), "... so the rule stays on beside the turned car (" + std::to_string(int(yaw)) + " degrees)");
  }
  // a camera 5 cm outside the long side of a turned car: the rule is on (the old margin of 0.1 m turned it off)
  {
    const double a = 45.0 * 3.14159265358979323846 / 180.0;
    const float axis_x[3] = {float(std::cos(a)), 0.0f, float(-std::sin(a))};
    cases::Box turned = {{0.0f, 0.0f, 0.0f}, {0.9f, 0.7f, 2.25f}, 45.0f, 0.0f, 0.0f};
    // put the camera 0.95 m from the centre along the box's x axis: the box's centre is -0.95 along it
    turned.centre[0] = -axis_x[0] * 0.95f;
    turned.centre[2] = -axis_x[2] * 0.95f;
    Check(pane::CabinFrameUsable(cases::FrameOf(turned)), "a camera 5 cm outside the long side of a turned car: the rule is on");
    turned.centre[0] = -axis_x[0] * 0.85f;
    turned.centre[2] = -axis_x[2] * 0.85f;
    Check(!pane::CabinFrameUsable(cases::FrameOf(turned)), "a camera 5 cm inside it: the rule is off");
  }
  pane::Frame bad = car;
  bad.half[1] = -1.0f;
  Check(!pane::CabinFrameUsable(bad), "a negative size is no box");
  bad = car;
  bad.half[1] = std::numeric_limits<float>::infinity();
  Check(!pane::CabinFrameUsable(bad), "an infinite size is no box");
  bad = car;
  bad.centre[2] = std::nanf("");
  Check(!pane::CabinFrameUsable(bad), "a NaN centre is no box");
  bad = car;
  bad.axes[1][1] = std::nanf("");
  Check(!pane::CabinFrameUsable(bad), "a NaN axis is no box");
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------- the numbers
void TestNumbers(const std::filesystem::path& gpu) {
  const std::string common = ReadAll(gpu / "hlsl/car_rt_common.hlsli");
  const std::string glass_shader = ReadAll(gpu / "hlsl/car_rt_refl_glass.hlsli");
  const std::string pane_shader = ReadAll(gpu / "hlsl/city_rt_pane.hlsli");
  Check(!common.empty() && !glass_shader.empty() && !pane_shader.empty(), "the shader files are there");
  // the flag: the instance table's, the scene rules', the shader file's and this test's
  Check(mcla::gpu::car_rt_rules::kFlagSeeThrough == 0x400u && cases::kSeeThrough == 0x400u, "the see-through flag is 0x400 in the scene rules and the cases");
  Check(Declared(common, "CAR_RT_FLAG_SEE_THROUGH") == double(mcla::gpu::car_rt_rules::kFlagSeeThrough), "hlsl/car_rt_common.hlsli CAR_RT_FLAG_SEE_THROUGH is the scene rules' kFlagSeeThrough");
  Check(Declared(common, "CAR_RT_MASK_BODY") == double(mcla::gpu::car_rt_rules::kMaskBody) && Declared(common, "CAR_RT_MASK_GLASS") == double(mcla::gpu::car_rt_rules::kMaskGlass) &&
            cases::kBody == mcla::gpu::car_rt_rules::kMaskBody && cases::kGlass == mcla::gpu::car_rt_rules::kMaskGlass && cases::kAfterWorld == mcla::gpu::car_rt_rules::kFlagAfterWorld,
        "the masks and the after-world flag of the cases are the scene rules'");
  // the pane's numbers are the glass reflection pass's: the header takes them from car_glass_rules.h, the shader file declares the same, car_rt_refl_glass.hlsli too
  Check(pane::kSlack == mcla::gpu::car_glass::kDepthSlack && pane::kSlackRel == mcla::gpu::car_glass::kDepthSlackRel && pane::kTMin == mcla::gpu::car_glass::kPrimaryTMin,
        "the slack and the start are car_glass_rules.h's");
  Check(float(Declared(glass_shader, "kGlassDepthSlack")) == pane::kSlack && float(Declared(glass_shader, "kGlassDepthSlackRel")) == pane::kSlackRel, "the glass reflection shader's slack is the same");
  {
    const std::string key = "primary.TMin = ";
    const size_t at = glass_shader.find(key);
    Check(at != std::string::npos && float(std::strtod(glass_shader.c_str() + at + key.size(), nullptr)) == pane::kTMin, "the glass reflection shader's primary ray starts at kPrimaryTMin too");
  }
  Check(float(Declared(pane_shader, "kPaneTMin")) == pane::kTMin && float(Declared(pane_shader, "kPaneSlack")) == pane::kSlack && float(Declared(pane_shader, "kPaneSlackRel")) == pane::kSlackRel &&
            float(Declared(pane_shader, "kPaneBoxPad")) == pane::kBoxPad,
        "hlsl/city_rt_pane.hlsli has the header's numbers");
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------- the wiring
// What no input can tell: that the shader and the host are wired to the decision and the push as this test ran them. The shader's wrapper that reads the push block runs on the software adapter
// (city_rt_pane_warp_test.cpp takes its text from the shader file), and the host's copies into the push are functions this test calls (FillPush, FillSampleShift, FrameParts), so what is
// pinned here is that the host calls them with the right fields, in order, and the one statement of the shader that cannot run on the host or the adapter, the ray query; each check
// ignores white space and the names of locals.
std::string Squash(const std::string& text) {
  std::string out;
  for (const char c : text) {
    if (c != ' ' && c != '\n' && c != '\t' && c != '\r') out.push_back(c);
  }
  return out;
}
bool HasSquashed(const std::string& text, const std::string& what) { return Squash(text).find(Squash(what)) != std::string::npos; }
// The tokens occur in the text in this order (not necessarily next to each other).
bool InOrder(const std::string& text, std::initializer_list<const char*> tokens) {
  const std::string squashed = Squash(text);
  size_t at = 0;
  for (const char* token : tokens) {
    const size_t found = squashed.find(Squash(token), at);
    if (found == std::string::npos) return false;
    at = found + 1;
  }
  return true;
}
// The statement that begins with `head` in the text, up to its semicolon.
std::string Statement(const std::string& text, const std::string& head) {
  const size_t at = text.find(head);
  if (at == std::string::npos) return std::string();
  return text.substr(at, text.find(';', at) - at);
}
// The text with its comments and string literals blanked (same length, so positions stay), for reading the code's own shape.
std::string Blanked(const std::string& text) {
  std::string out = text;
  size_t i = 0;
  while (i < out.size()) {
    if (out.compare(i, 2, "//") == 0) {
      while (i < out.size() && out[i] != '\n') out[i++] = ' ';
    } else if (out.compare(i, 2, "/*") == 0) {
      const size_t end = out.find("*/", i + 2);
      const size_t stop = end == std::string::npos ? out.size() : end + 2;
      while (i < stop) {
        if (out[i] != '\n') out[i] = ' ';
        ++i;
      }
    } else if (out[i] == '"') {
      ++i;
      while (i < out.size() && out[i] != '"') {
        if (out[i] == '\\' && i + 1 < out.size()) out[i++] = ' ';
        out[i++] = ' ';
      }
      if (i < out.size()) ++i;
    } else {
      ++i;
    }
  }
  return out;
}
size_t CountOf(const std::string& text, const std::string& what) {
  size_t count = 0;
  for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++count;
  return count;
}
// The arguments of the one call that begins with `head` (which ends at its opening parenthesis), each with its white space removed; empty if the call is not there exactly once.
std::vector<std::string> CallArgs(const std::string& text, const std::string& head) {
  std::vector<std::string> args;
  const std::string code = Blanked(text);
  if (CountOf(code, head) != 1) return args;
  size_t i = code.find(head) + head.size();
  int depth = 0;
  std::string current;
  for (; i < code.size(); ++i) {
    const char c = code[i];
    if (depth == 0 && (c == ',' || c == ')')) {
      args.push_back(Squash(current));
      if (c == ')') return args;
      current.clear();
      continue;
    }
    if (c == '(' || c == '[' || c == '{') ++depth;
    if (c == ')' || c == ']' || c == '}') --depth;
    current.push_back(c);
  }
  return std::vector<std::string>();
}
// The text from the end of the previous statement or block (a ; { or }) up to `at`, comments blanked: what the statement that begins at `at` is part of, if anything.
std::string RawStatementPrefix(const std::string& text, size_t at) {
  const std::string code = Blanked(text);
  const size_t from = code.find_last_of(";{}", at == 0 ? 0 : at - 1);
  const size_t start = from == std::string::npos ? 0 : from + 1;
  return code.substr(start, at - start);
}
std::string StatementPrefix(const std::string& text, size_t at) { return Squash(RawStatementPrefix(text, at)); }
bool EndsWith(const std::string& text, const std::string& tail) { return text.size() >= tail.size() && text.compare(text.size() - tail.size(), tail.size(), tail) == 0; }
bool IsIdentifier(const std::string& text) {
  if (text.empty() || (text[0] >= '0' && text[0] <= '9')) return false;
  for (const char c : text) {
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  return true;
}

void TestWiring(const std::filesystem::path& gpu) {
  const std::string shader = ReadAll(gpu / "hlsl/city_rt_shadow_cs.hlsl");
  const std::string host = ReadAll(gpu / "city_rt_shadow.cpp");
  const std::string host_h = ReadAll(gpu / "city_rt_shadow.h");
  const std::string scene = ReadAll(gpu / "car_rt_scene.cpp");
  const std::string instances = ReadAll(gpu / "car_rt_instances.cpp");
  Check(!shader.empty() && !host.empty() && !host_h.empty() && !scene.empty() && !instances.empty(), "the shader and its host are there");
  // the shader: the pass includes the decision, casts the ray the decision asks for, and asks the decision for a vehicle pixel
  Check(Has(shader, "#include \"city_rt_pane.hlsli\""), "the shadow shader includes the decision");
  const size_t cast = shader.find("PaneHit PaneCast(float3 direction, float tmin, float tmax)");
  const size_t wrapper = shader.find("bool SeenThroughPane(", cast);
  Check(cast != std::string::npos && wrapper != std::string::npos && shader.find("void AddWave(", wrapper) != std::string::npos, "the shadow shader has PaneCast and SeenThroughPane");
  const std::string cast_body = cast == std::string::npos || wrapper == std::string::npos ? std::string() : shader.substr(cast, wrapper - cast);
  Check(HasSquashed(cast_body, "primary.Origin = float3(0.0, 0.0, 0.0);") && HasSquashed(cast_body, "primary.Direction = direction;") && HasSquashed(cast_body, "primary.TMin = tmin;") &&
            HasSquashed(cast_body, "primary.TMax = tmax;") && HasSquashed(cast_body, "TraceRayInline(gCarRtTlas, RAY_FLAG_NONE, CAR_RT_MASK_BODY | CAR_RT_MASK_GLASS, primary)") &&
            HasSquashed(cast_body, "RayQuery<RAY_FLAG_FORCE_OPAQUE>") && HasSquashed(cast_body, "result.t = found.CommittedRayT();") &&
            HasSquashed(cast_body, "result.flags = CarRtLoadInstance(found.CommittedInstanceIndex()).flags;") && HasSquashed(cast_body, "result.hit = found.CommittedStatus() == COMMITTED_TRIANGLE_HIT;"),
        "PaneCast casts the ray it is given against the player's body and glass and gives back the nearest hit's distance and the instance's flags unchanged");
  Check(HasSquashed(shader, "!(vehicle && SeenThroughPane(id.xy, size, t))"), "main leaves the pixel the window rule takes out of the sun trace");
  Check(!Has(shader, "CAR_RT_MASK_GLASS) != 0u"), "the glass mask is no stand-in for a window (lamp lenses and the opaque glass carry it)");
  Check(InOrder(shader, {"float4 light;", "float4 car_centre;", "uint4 car_frame;"}), "the push block ends with the car's box: centre and first half size, then the other words, after the sun");
  // the host: the push block, the box's words and flag, the shift of the depth image's pixels, the scene's and the list's plumbing
  Check(Has(host_h, "static_assert(sizeof(Push) == 128);") && InOrder(host_h, {"float light[4];", "float car_centre[4];", "uint32_t car_frame[4];", "};", "static_assert(sizeof(Push) == 128);"}),
        "the host's push block is 128 bytes and ends with the car's box, centre first, after the sun");
  // FillPush: called once, with the setting (itself or a local that holds it), the player's frame, the push's two box fields and the flag; what it returns is ored into the push's flags (in the
  // statement or through a local), and that is the only place the host ors the flag in. Locals, reindenting and the like change nothing here.
  const std::vector<std::string> fill = CallArgs(host, "city_rt_pane::FillPush(");
  const size_t fill_at = host.find("city_rt_pane::FillPush(");
  const std::string fill_prefix = fill_at == std::string::npos ? std::string() : StatementPrefix(host, fill_at);
  const std::string rule_get = "mcla_gpu_city_rt_window_rule.Get()";
  bool fill_setting = false, fill_result = false;
  if (fill.size() == 5) {
    fill_setting = EndsWith(fill[0], rule_get) || (IsIdentifier(fill[0]) && HasSquashed(host, fill[0] + "=larecomp::settings::" + rule_get + ";"));
    if (fill_prefix == "push.slots[3]|=" || fill_prefix == "push.slots[3]=push.slots[3]|") {
      fill_result = true;
    } else if (EndsWith(fill_prefix, "=")) {
      // `<type> name = FillPush(...);` and the local goes into the flags later
      const std::string raw = RawStatementPrefix(host, fill_at);
      const size_t end = raw.find_last_not_of(" \t\r\n=");
      size_t start = end == std::string::npos ? 0 : end + 1;
      while (start > 0 && IsIdentifier(raw.substr(start - 1, 1))) --start;
      const std::string local = end == std::string::npos ? std::string() : raw.substr(start, end + 1 - start);
      fill_result = IsIdentifier(local) && (HasSquashed(host, "push.slots[3]|=" + local + ";") || HasSquashed(host, "push.slots[3]=push.slots[3]|" + local + ";"));
    }
  }
  Check(fill.size() == 5 && fill_setting && fill[1] == "view.player_frame" && fill[2] == "push.car_centre" && fill[3] == "push.car_frame" && fill[4] == "rules::kFlagPaneBox" && fill_result &&
            CountOf(Blanked(host), "kFlagPaneBox") == 1,
        "the host ors what FillPush says into the push's flags, with the setting, the player's frame, the push's two box fields and the flag, and nowhere else sets the flag");
  // FillSampleShift: called once, with the frame's raster shift, the render size and the depth image's size (each itself or a local) and the push's two shift words.
  const std::vector<std::string> shift = CallArgs(host, "rules::FillSampleShift(");
  bool shift_args = shift.size() == 6 && shift[4] == "push.bounds_min[3]" && shift[5] == "push.bounds_max[3]";
  const char* const shift_inputs[4] = {"in.raster_jitter", "in.render_size", "in.depth->width", "in.depth->height"};
  for (int k = 0; shift_args && k < 4; ++k) shift_args = shift[size_t(k)] == shift_inputs[k] || IsIdentifier(shift[size_t(k)]);
  Check(shift_args, "the host gives the depth image's sample shift to the push's two shift words from the frame's raster shift, the render size and the depth image's size");
  // ... on every frame: the call is a statement of Record's own body, or of a plain block in it, not part of an if, an else, a loop or a lambda (which route the frame takes changes nothing about
  // where its pixels sample).
  const size_t shift_at = host.find("rules::FillSampleShift(");
  const std::string host_code = Blanked(host);
  const size_t record = host_code.find("CityRtShadow::Result CityRtShadow::Record(");
  const size_t body = record == std::string::npos ? record : host_code.find('{', record);
  bool every_frame = body != std::string::npos && shift_at != std::string::npos && body < shift_at && StatementPrefix(host, shift_at).empty();
  std::vector<size_t> open_blocks;
  for (size_t i = body; every_frame && i < shift_at; ++i) {
    if (host_code[i] == '{') open_blocks.push_back(i);
    if (host_code[i] == '}' && !open_blocks.empty()) open_blocks.pop_back();
  }
  for (size_t k = 1; every_frame && k < open_blocks.size(); ++k) {
    const size_t before = host_code.find_last_not_of(" \t\r\n", open_blocks[k] - 1);
    every_frame = before != std::string::npos && std::string(";{}").find(host_code[before]) != std::string::npos;
  }
  Check(every_frame && !open_blocks.empty(), "the host gives the sample shift on every frame: the call stands in Record's own body, with no if, else or loop around or before it");
  Check(HasSquashed(scene, "view_.player_frame = cars.player_frame;"), "the scene hands the pass the list's frame");
  // the hidden switch that turns the rule off to compare: on by default, debug only, in the three files a setting is listed in
  const std::string settings_h = ReadAll(gpu / "../settings/generated/settings_gpu.h");
  const size_t row = settings_h.find("REX_SETTING(bool, mcla_gpu_city_rt_window_rule, true, ");
  const size_t row_end = row == std::string::npos ? row : settings_h.find(";\n", row);
  Check(row != std::string::npos && settings_h.substr(row, row_end - row).find("rex::kDebugOnly") != std::string::npos &&
            Has(ReadAll(gpu / "../settings/generated/settings_meta.inc"), "{\"mcla_gpu_city_rt_window_rule\", \"MCLA/GPU\"},") &&
            Has(ReadAll(gpu / "../settings/generated/manifest.json"), "\"mcla_gpu_city_rt_window_rule\": {"),
        "the window rule's switch is a debug-only setting, on by default, with its entries");
  // the instance list: each listed draw of the player's car goes to the frame's parts (tyres marked by the tyre shader), the frame is made once the draws are in, and a window's row is marked
  Check(InOrder(instances, {"frame_parts_.Begin()", "frame_parts_.Add(item.transform, ref, draw.vs == rr::kTyreVs)", "list_.player_frame = frame_parts_.Frame()"}) &&
            HasSquashed(instances, "ci::MarkPlayerRow(&list_.rows.back(), draw.ps);"),
        "the list builds the player's frame through FrameParts from each listed draw (tyres marked by the tyre shader) and marks the windows' rows through MarkPlayerRow");
}

}  // namespace

int main(int argc, char** argv) {
  std::filesystem::path gpu = std::filesystem::path(__FILE__).parent_path();
  if (argc > 1) gpu = argv[1];
  if (!std::filesystem::exists(gpu / "hlsl/city_rt_pane.hlsli")) {
    std::printf("city_rt_pane_test: %s has no hlsl/city_rt_pane.hlsli: give it the src/gpu folder\n", gpu.string().c_str());
    return 2;
  }
  TestCases();
  TestFrameTwin();
  TestPack();
  TestMakeFrame();
  TestCamera();
  TestNumbers(gpu);
  TestWiring(gpu);
  if (g_failed != 0) {
    std::printf("city_rt_pane_test: %d of %d checks FAILED\n", g_failed, g_checks);
    return 1;
  }
  std::printf("city_rt_pane_test: %d checks passed\n", g_checks);
  return 0;
}
