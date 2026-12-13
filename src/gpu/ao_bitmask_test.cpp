// Finite-thickness AO against a cosine-weighted geometric reference.
#include "ao_stable_twin.h"
#include "ao_visibility.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>

namespace h = mcla::gpu::ao_halo;
namespace t = mcla::gpu::ao_stable_twin;
using h::V3;

namespace {
constexpr float kInf = 60000.0f;
constexpr float kTanY = 0.5773503f;
constexpr float kPoleRadius = 0.12f;
constexpr float kBarRadius = 0.055f;

enum class Kind { kRoad, kPole, kBars, kKerb, kCorner };
struct Scene {
  const char* name;
  Kind kind;
  V3 receiver;
  V3 normal;
};
constexpr std::array<Scene, 5> kScenes{{
    {"road", Kind::kRoad, {-0.18f, -1.5f, 6.5f}, {0, 1, 0}},
    {"pole", Kind::kPole, {0.05f, 1.8f, 8.0f}, {0, 0, -1}},
    {"bars", Kind::kBars, {0.05f, 1.8f, 8.0f}, {0, 0, -1}},
    {"kerb", Kind::kKerb, {-0.18f, -1.5f, 6.5f}, {0, 1, 0}},
    {"corner", Kind::kCorner, {-0.18f, -1.5f, 6.5f}, {0, 1, 0}},
}};

float Box(V3 o, V3 d, V3 lo, V3 hi) {
  float near_t = 1e-4f, far_t = kInf;
  const float origin[] = {o.x, o.y, o.z}, dir[] = {d.x, d.y, d.z};
  const float lower[] = {lo.x, lo.y, lo.z}, upper[] = {hi.x, hi.y, hi.z};
  for (int i = 0; i < 3; ++i) {
    if (std::fabs(dir[i]) < 1e-8f) {
      if (origin[i] < lower[i] || origin[i] > upper[i]) return kInf;
      continue;
    }
    float a = (lower[i] - origin[i]) / dir[i], b = (upper[i] - origin[i]) / dir[i];
    if (a > b) std::swap(a, b);
    near_t = std::max(near_t, a);
    far_t = std::min(far_t, b);
    if (near_t > far_t) return kInf;
  }
  return near_t;
}

float Cylinder(V3 o, V3 d, float x, float z, float radius) {
  const float dx = o.x - x, dz = o.z - z;
  const float a = d.x * d.x + d.z * d.z;
  if (a < 1e-10f) return kInf;
  const float b = dx * d.x + dz * d.z;
  const float disc = b * b - a * (dx * dx + dz * dz - radius * radius);
  if (disc < 0.0f) return kInf;
  const float root = std::sqrt(disc);
  for (float q : {(-b - root) / a, (-b + root) / a}) {
    const float y = o.y + q * d.y;
    if (q > 1e-4f && y > -1.5f && y < 5.5f) return q;
  }
  return kInf;
}

// All intersections are real 3D geometry, used by both the depth image and the reference.
float Hit(Kind kind, V3 o, V3 d) {
  float hit = kInf;
  if (d.y < -1e-7f) {
    const float q = (-1.5f - o.y) / d.y;
    if (q > 1e-4f) hit = q;
  }
  if ((kind == Kind::kPole || kind == Kind::kBars) && d.z > 1e-7f) {
    const float q = (8.0f - o.z) / d.z;
    if (q > 1e-4f) hit = std::min(hit, q);
  }
  if (kind == Kind::kPole) hit = std::min(hit, Cylinder(o, d, 0.25f, 6.8f, kPoleRadius));
  if (kind == Kind::kBars) {
    for (float x : {-0.55f, 0.15f, 0.85f}) hit = std::min(hit, Cylinder(o, d, x, 6.8f, kBarRadius));
  }
  if (kind == Kind::kKerb) hit = std::min(hit, Box(o, d, {0.3f, -1.5f, 3.0f}, {3.0f, -1.25f, 10.0f}));
  if (kind == Kind::kCorner) hit = std::min(hit, Box(o, d, {0.35f, -1.5f, 3.0f}, {3.0f, 5.5f, 10.0f}));
  return hit;
}

V3 PixelRay(int x, int y, int w, int height, float tan_y = kTanY) {
  return h::Normalize({(2.0f * (float(x) + 0.5f) / float(w) - 1.0f) * tan_y * float(w) / float(height),
                       (1.0f - 2.0f * (float(y) + 0.5f) / float(height)) * tan_y, 1.0f});
}

// Cosine-weighted disk integration over a hemisphere, with the renderer's linear distance ramp.
float Reference(Kind kind, V3 p, V3 normal, const h::Params& params) {
  const V3 tangent = {1, 0, 0};
  const V3 bitangent = h::Cross(normal, tangent);
  double blocked = 0.0;
  constexpr int kRings = 192, kAngles = 384;
  for (int r = 0; r < kRings; ++r) {
    const float u = (float(r) + 0.5f) / float(kRings);
    const float radius = std::sqrt(u), up = std::sqrt(1.0f - u);
    for (int a = 0; a < kAngles; ++a) {
      const float angle = 2.0f * h::kPi * (float(a) + 0.5f) / float(kAngles);
      const V3 ray = tangent * (radius * std::cos(angle)) + bitangent * (radius * std::sin(angle)) + normal * up;
      const float distance = Hit(kind, p + normal * 0.001f, ray);
      if (distance < params.radius) blocked += h::Falloff(distance, params.radius, params.ratio);
    }
  }
  return float(1.0 - blocked / double(kRings * kAngles));
}

struct Result { float mean = 0, deviation = 0, min = 1, max = 0; };
struct Candidate { float worst_thin_ratio = 0, worst_leak = 0; };
template <class F> Result Frames(F evaluate) {
  Result result;
  std::array<float, 13> values{};
  for (int i = 0; i < 13; ++i) {
    values[i] = evaluate(i);
    result.mean += values[i] / 13.0f;
    result.min = std::min(result.min, values[i]);
    result.max = std::max(result.max, values[i]);
  }
  for (float v : values) result.deviation += (v - result.mean) * (v - result.mean) / 13.0f;
  result.deviation = std::sqrt(result.deviation);
  return result;
}

int main_impl(int height, std::array<Candidate, 8>& candidates) {
  const int width = height * 16 / 9;
  h::Params params;
  params.power = 1.0f;
  params.floor = 0.0f;
  params.noise_lattice = 13;
  t::GiParams gi;
  gi.ao = params;
  gi.noise_lattice = 13;
  gi.far_reach = 0;
  gi.far_steps = 0;
  gi.facing_weight = 0;
  float tolerance = 0;
  int failures = 0;
  for (const Scene& scene : kScenes) {
    // A low, wide view sees the base of the solid wall instead of its edge.
    // This deliberately severe synthetic view also exposes more finite-depth leak.
    const V3 camera = scene.kind == Kind::kCorner ? V3{-0.2f, -1.49f, 9.0f} : V3{0, 0, 0};
    const float tan_y = scene.kind == Kind::kCorner ? 4.0f : kTanY;
    const float angle = scene.kind == Kind::kCorner ? std::atan2(scene.receiver.x - camera.x, scene.receiver.z - camera.z) : 0.0f;
    const V3 right = {std::cos(angle), 0, -std::sin(angle)};
    const V3 relative = scene.receiver - camera;
    const V3 forward = scene.kind == Kind::kCorner ? h::Normalize(relative) : V3{0, 0, 1};
    const V3 up = h::Cross(forward, right);
    const float depth = h::Dot(relative, forward);
    const float u = (h::Dot(relative, right) / depth / (tan_y * float(width) / float(height)) + 1.0f) * 0.5f;
    const float v = (1.0f - h::Dot(relative, up) / depth / tan_y) * 0.5f;
    const int px = int(u * width), py = int(v * height);
    t::ChainInput input;
    input.width = width;
    input.height = height;
    input.tan_y = tan_y;
    input.depth = [&](int x, int y) {
      const V3 view = PixelRay(x, y, width, height, tan_y);
      const V3 ray = right * view.x + up * view.y + forward * view.z;
      return std::min(Hit(scene.kind, camera, ray) * view.z, kInf);
    };
    input.colour = [](int, int) { return t::Rgb{}; };
    const auto chains = t::BuildChains(input, params);
    h::Scene raster;
    raster.width = width; raster.height = height; raster.tan_y = tan_y;
    raster.tan_x = tan_y * float(width) / float(height);
    raster.depth = [&](int x, int y) { return t::Depth0(chains, x, y); };
    raster.vehicle = [](int, int) { return false; };
    const V3 view_point = t::ViewPosOf(chains, float(px) + 0.5f, float(py) + 0.5f, t::Depth0(chains, px, py));
    const V3 point = camera + right * view_point.x + up * view_point.y + forward * view_point.z;
    const float truth = Reference(scene.kind, point, scene.normal, params);
    const V3 view_normal = {h::Dot(scene.normal, right), h::Dot(scene.normal, up), h::Dot(scene.normal, forward)};
    const float normal_match = h::Dot(t::NormalOf(chains, px, py), view_normal);
    if (normal_match < 0.99f) { std::printf("FAIL %s: receiver normal %.4f\n", scene.name, normal_match); ++failures; }
    const auto horizon = Frames([&](int frame) { return h::Visibility(raster, params, px, py, frame); });
    gi.thickness = 0; gi.thickness_distance = 0;
    const auto solid = Frames([&](int frame) { return t::GiMain(chains, gi, px, py, frame).visibility; });
    if (height >= 1080 && scene.kind == Kind::kCorner && std::fabs(solid.mean - truth) > 0.05f) {
      std::printf("FAIL corner: solid differs from geometric reference by %.5f (limit 0.05)\n", std::fabs(solid.mean - truth));
      ++failures;
    }
    const float parity = std::fabs(horizon.mean - solid.mean);
    float max_parity = 0.0f;
    for (int frame = 0; frame < 13; ++frame) {
      max_parity = std::max(max_parity, std::fabs(h::Visibility(raster, params, px, py, frame) -
                                                   t::GiMain(chains, gi, px, py, frame).visibility));
    }
    if (max_parity > 1.0f / 32.0f) { std::printf("FAIL %s: solid per-frame parity %.5f\n", scene.name, max_parity); ++failures; }
    if (scene.kind == Kind::kRoad) {
      // Fixed before scoring thin objects: one sector plus the road's measured bias and two standard deviations.
      tolerance = 1.0f / 32.0f + std::fabs(solid.mean - truth) + 2.0f * solid.deviation;
      std::printf("height=%d road reference=%.5f bitmask=%.5f sd=%.5f tolerance=%.5f\n", height, truth, solid.mean, solid.deviation, tolerance);
    }
    std::printf("%s reference=%.5f horizon=%.5f solid=%.5f parity=%.5f max_parity=%.5f frames=[%.5f,%.5f]\n",
                scene.name, truth, horizon.mean, solid.mean, parity, max_parity, horizon.min, horizon.max);
    if ((scene.kind == Kind::kPole || scene.kind == Kind::kBars) && horizon.mean >= truth - tolerance) {
      std::printf("FAIL %s: horizon control did not exceed the fixed tolerance\n", scene.name); ++failures;
    }
    constexpr float thicknesses[] = {0.1f, 0.25f, 0.5f, mcla::gpu::ao_visibility::kThickness};
    static_assert(thicknesses[3] == 1.0f, "the chosen visibility thickness is one metre");
    for (int distance = 0; distance < 2; ++distance) {
      for (int i = 0; i < 4; ++i) {
        gi.thickness = thicknesses[i];
        gi.thickness_distance = distance ? 0.1f : 0.0f;
        const auto sample = Frames([&](int frame) { return t::GiMain(chains, gi, px, py, frame).visibility; });
        const float error = std::fabs(sample.mean - truth);
        const float leak = std::max(sample.mean - truth, 0.0f);
        Candidate& candidate = candidates[distance * 4 + i];
        if (scene.kind == Kind::kPole || scene.kind == Kind::kBars) {
          candidate.worst_thin_ratio = std::max(candidate.worst_thin_ratio, error / tolerance);
        }
        if (scene.kind == Kind::kKerb || scene.kind == Kind::kCorner) {
          candidate.worst_leak = std::max(candidate.worst_leak, std::max(sample.mean - solid.mean, 0.0f));
        }
        if (height >= 1080 && i == 3 && distance == 0) {
          if ((scene.kind == Kind::kPole || scene.kind == Kind::kBars) && error >= tolerance) {
            std::printf("FAIL %s: chosen thickness thin error/tolerance %.5f\n", scene.name, error / tolerance);
            ++failures;
          }
          if (scene.kind == Kind::kKerb || scene.kind == Kind::kCorner) {
            const float relative_leak = std::max(sample.mean - solid.mean, 0.0f);
            // 1080/2160 means: kerb 0, corner 0.12709/0.11924. The
            // bounds leave 0.005 and at least 0.0129 of margin respectively.
            const float max_leak = scene.kind == Kind::kKerb ? 0.005f : 0.14f;
            std::printf("  chosen relative leak %.5f (limit %.3f)\n", relative_leak, max_leak);
            if (relative_leak > max_leak) {
              std::printf("FAIL %s: chosen thickness leak exceeds the solid twin\n", scene.name);
              ++failures;
            }
          }
        }
        std::printf("  thickness=%.2f distance=%.2f value=%.5f error=%.5f leak=%.5f sd=%.5f\n",
                    gi.thickness, gi.thickness_distance, sample.mean, error, leak, sample.deviation);
      }
    }
  }
  return failures;
}

t::Chains GrazingRoadChains() {
  constexpr int width = 640, height = 360;
  constexpr float tan_y = 0.39391077f;  // 43-degree vertical field of view
  constexpr float camera_height = 0.55f;
  constexpr float pitch = 0.095f;
  h::Params params;
  t::ChainInput input;
  input.width = width;
  input.height = height;
  input.tan_y = tan_y;
  input.depth = [=](int, int y) {
    const float ry = (1.0f - 2.0f * (float(y) + 0.5f) / float(height)) * tan_y;
    const float denominator = std::cos(pitch) * ry + std::sin(pitch);
    return denominator < -1e-6f ? std::min(-camera_height / denominator, kInf) : kInf;
  };
  input.colour = [](int, int) { return t::Rgb{}; };
  return t::BuildChains(input, params);
}

// An unobstructed road seen from a low, slightly upward-facing camera. The normal and depth
// come from one plane; the final visibility uses the game's power, not unshaped sector counts.
int GrazingRoad() {
  constexpr int width = 640, height = 360;
  constexpr float tan_y = 0.39391077f;
  h::Params params;
  params.noise_lattice = 13;
  const auto chains = GrazingRoadChains();
  h::Scene raster;
  raster.width = width; raster.height = height; raster.tan_y = tan_y; raster.tan_x = chains.tan_x;
  raster.depth = [&](int x, int y) { return t::Depth0(chains, x, y); };
  raster.vehicle = [](int, int) { return false; };
  int failures = 0;
  for (int slices : {1, 3}) {
    params.slices = slices;
    t::GiParams gi;
    gi.ao = params; gi.thickness = mcla::gpu::ao_visibility::kThickness; gi.noise_lattice = 13;
    gi.far_reach = 0; gi.far_steps = 0; gi.facing_weight = 0;
    double finite = 0, horizon = 0;
    int count = 0;
    for (int y = 310; y <= 330; y += 5) for (int x = 270; x <= 370; x += 20) {
      for (int frame = 0; frame < 13; ++frame) {
        finite += t::GiMain(chains, gi, x, y, frame).visibility;
        horizon += h::Visibility(raster, params, x, y, frame);
        ++count;
      }
    }
    finite /= count; horizon /= count;
    // At one slice the legacy search itself falls below 0.97 at this grazing angle. It is a
    // useful local reference: discretisation should not add more than 0.004 darkening.
    const double minimum = slices == 1 ? 0.955 : 0.97;
    const bool ok = finite >= minimum && finite >= horizon - 0.004;
    std::printf("%s grazing open road (%d slices): bitmask %.6f horizon %.6f; minimum %.3f, max extra darkening 0.004\n",
                ok ? "PASS" : "FAIL", slices, finite, horizon, minimum);
    failures += !ok;
  }
  return failures;
}
}  // namespace

int main(int argc, char** argv) {
  const bool smoke = argc == 2 && std::string_view(argv[1]) == "--smoke";
  if (smoke) std::printf("270-line smoke: resolution-specific thickness and corner checks are not run\n");
  std::array<Candidate, 8> candidates{};
  int failed = GrazingRoad() + main_impl(smoke ? 270 : 1080, candidates);
  if (!smoke) failed += main_impl(2160, candidates);
  constexpr float thicknesses[] = {0.1f, 0.25f, 0.5f, mcla::gpu::ao_visibility::kThickness};
  for (int i = 0; i < 8; ++i) {
    const auto& c = candidates[i];
    std::printf("candidate thickness=%.2f distance=%.2f worst_thin/tolerance=%.3f worst_relative_leak=%.5f\n",
                thicknesses[i % 4], i < 4 ? 0.0f : 0.1f, c.worst_thin_ratio, c.worst_leak);
  }
  std::printf("%s: %d invariant failures\n", failed ? "FAIL" : "PASS", failed);
  return failed ? 1 : 0;
}
