// Check of the occlusion's use of the G-buffer's normal plane (ao_gbuffer.h, hlsl/ao_gbuffer_normal.hlsli, hlsl/ao_normal_ps.hlsl, the consumers' passes). A program of its own: it
// needs no renderer, no ReXGlue and no GPU, and exits 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_ao_gbuffer_test     (src/gpu/CMakeLists.txt)
//   <build dir>/src/gpu/larecomp_ao_gbuffer_test [<src/gpu dir>] [--print]
//
// It checks: the camera's rows (they turn a world direction into view space as ao.cpp FillPush turns the sun's, and a plane seen through a synthetic camera has the same normal from
// the depth's neighbours as from the G-buffer), the pick of a pixel's normal (no data, a normal that faces away, a grazing one), the depth's low bits (the vehicle mark and the
// source of a half size pixel, one unit in the last place or so), the facing of a sample's surface from its normal against the depth's way on planes, the choice of the camera, the
// frame's decision and its reasons, the images and slots; then it compiles hlsl/ao_gbuffer_normal.hlsli ITSELF as C++ (through the shim of the HLSL vector types below) and
// compares each function with the twin on random inputs. Given the src/gpu folder it also reads the sources: the setting, the passes' fields, the registration of the new pass.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "ao_gbuffer.h"
#include "gbuffer_rules.h"
#include "gbuffer_types.h"
#include "setting_source.h"

// ---------------------------------------------------------------------------
// the .hlsli as C++: the shim of what the two files use (gbuffer_common.hlsli first, as the shaders include it)
// ---------------------------------------------------------------------------
namespace hlsl_shim {
typedef unsigned int uint;
struct float2 {
  float x = 0, y = 0;
  float2() = default;
  float2(float a, float b) : x(a), y(b) {}
};
struct float3 {
  float x = 0, y = 0, z = 0;
  float3() = default;
  float3(float a, float b, float c) : x(a), y(b), z(c) {}
};
struct float4 {
  float x = 0, y = 0, z = 0, w = 0;
  float4() = default;
  float4(float a, float b, float c, float d) : x(a), y(b), z(c), w(d) {}
};
inline float2 operator*(float2 a, float s) { return float2(a.x * s, a.y * s); }
inline float3 operator+(float3 a, float3 b) { return float3(a.x + b.x, a.y + b.y, a.z + b.z); }
inline float3 operator-(float3 a, float3 b) { return float3(a.x - b.x, a.y - b.y, a.z - b.z); }
inline float3 operator*(float3 a, float s) { return float3(a.x * s, a.y * s, a.z * s); }
inline float3 operator*(float3 a, float3 b) { return float3(a.x * b.x, a.y * b.y, a.z * b.z); }
inline float abs(float v) { return std::fabs(v); }
inline float sqrt(float v) { return std::sqrt(v); }
inline float saturate(float v) { return std::min(std::max(v, 0.0f), 1.0f); }
inline float3 sqrt(float3 v) { return float3(std::sqrt(v.x), std::sqrt(v.y), std::sqrt(v.z)); }
inline float3 saturate(float3 v) { return float3(saturate(v.x), saturate(v.y), saturate(v.z)); }
inline float dot(float3 a, float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float3 cross(float3 a, float3 b) { return float3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
inline float3 normalize(float3 v) { return v * (1.0f / std::sqrt(dot(v, v))); }
inline uint asuint(float f) {
  uint u;
  std::memcpy(&u, &f, sizeof(u));
  return u;
}
inline float asfloat(uint u) {
  float f;
  std::memcpy(&f, &u, sizeof(f));
  return f;
}
#include "hlsl/gbuffer_common.hlsli"
#include "hlsl/ao_gbuffer_normal.hlsli"
}  // namespace hlsl_shim

namespace gb = mcla::gpu::gbuffer;
namespace ag = mcla::gpu::ao_gbuffer;

namespace {

int g_checks = 0;
int g_failed = 0;
bool g_print = false;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what.c_str());
  }
}
std::string Num(const char* fmt, double a, double b = 0.0, double c = 0.0, double d = 0.0) {
  char buf[400];
  std::snprintf(buf, sizeof(buf), fmt, a, b, c, d);
  return buf;
}

bool Slurp(const std::string& path, std::string* out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream text;
  text << in.rdbuf();
  *out = text.str();
  return true;
}
bool Has(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }
size_t Count(const std::string& text, const std::string& needle) {
  size_t n = 0;
  for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) ++n;
  return n;
}

struct Lcg {
  uint32_t state = 20261120u;
  float Next() {  // 0 to 1
    state = state * 1664525u + 1013904223u;
    return float(state >> 8) / float(1u << 24);
  }
  float Range(float lo, float hi) { return lo + (hi - lo) * Next(); }
  gb::Vec3 Direction() {
    const float z = Range(-1.0f, 1.0f);
    const float a = Range(0.0f, 6.2831853f);
    const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
    return {r * std::cos(a), r * std::sin(a), z};
  }
};

// The angle between two directions in degrees (atan2 of the cross product: acos of a float dot is only good to 0.02 degrees).
double AngleDegrees(gb::Vec3 a, gb::Vec3 b) {
  const double ax = a.x, ay = a.y, az = a.z, bx = b.x, by = b.y, bz = b.z;
  const double cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
  return std::atan2(std::sqrt(cx * cx + cy * cy + cz * cz), ax * bx + ay * by + az * bz) * 180.0 / 3.14159265358979323846;
}

// A camera of the game's: its view inverse as the game keeps it (row vectors: row 0 the right axis in world space, row 1 up, row 2 BACK, the game's view space looks along -z).
struct Camera {
  double m[4][4] = {};
  double right[3], up[3], forward[3];
  double position[3];
};
Camera MakeCamera(Lcg& rng) {
  Camera c;
  // yaw, pitch and roll of a right handed world with y up
  const double yaw = rng.Range(0.0f, 6.2831853f), pitch = rng.Range(-0.6f, 0.6f), roll = rng.Range(-0.2f, 0.2f);
  double f[3] = {std::cos(pitch) * std::sin(yaw), std::sin(pitch), -std::cos(pitch) * std::cos(yaw)};  // looks along -z at yaw 0
  const double world_up[3] = {0, 1, 0};
  double r[3] = {f[1] * world_up[2] - f[2] * world_up[1], f[2] * world_up[0] - f[0] * world_up[2], f[0] * world_up[1] - f[1] * world_up[0]};
  double rl = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
  for (double& v : r) v /= rl;
  double u[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};
  // roll about the forward axis
  const double cr = std::cos(roll), sr = std::sin(roll);
  double r2[3], u2[3];
  for (int i = 0; i < 3; ++i) {
    r2[i] = cr * r[i] + sr * u[i];
    u2[i] = -sr * r[i] + cr * u[i];
  }
  for (int i = 0; i < 3; ++i) {
    c.right[i] = r2[i];
    c.up[i] = u2[i];
    c.forward[i] = f[i];
    c.m[0][i] = r2[i];
    c.m[1][i] = u2[i];
    c.m[2][i] = -f[i];  // the game's view space looks along -z: row 2 is the back
    c.position[i] = rng.Range(-500.0f, 500.0f);
    c.m[3][i] = c.position[i];
  }
  c.m[3][3] = 1.0;
  return c;
}

gb::Vec3 V(const double v[3]) { return {float(v[0]), float(v[1]), float(v[2])}; }

// ---------------------------------------------------------------------------
// the camera's rows
// ---------------------------------------------------------------------------
void RowChecks() {
  Lcg rng;
  double worst_axes = 0.0, worst_sun = 0.0;
  for (int i = 0; i < 2000; ++i) {
    const Camera cam = MakeCamera(rng);
    ag::Rows rows;
    if (!ag::RowsFromViewInverse(cam.m, &rows)) {
      Check(false, "a synthetic camera's view inverse was refused");
      break;
    }
    // the camera's own axes map to the view space's axes
    const gb::Vec3 right = ag::ToView(V(cam.right), rows), up = ag::ToView(V(cam.up), rows), fwd = ag::ToView(V(cam.forward), rows);
    worst_axes = std::max({worst_axes, AngleDegrees(right, {1, 0, 0}), AngleDegrees(up, {0, 1, 0}), AngleDegrees(fwd, {0, 0, 1})});
    // ao.cpp FillPush: view[j] = sum_i dir[i] * previous_.view.m[i][j] with the game's view matrix (the rotation part is the inverse of the view inverse's: its transpose), then
    // view[2] = -view[2]. The rows must give the same.
    const gb::Vec3 dir = rng.Direction();
    double view[3] = {};
    const double d[3] = {dir.x, dir.y, dir.z};
    for (int j = 0; j < 3; ++j) {
      for (int k = 0; k < 3; ++k) {
        view[j] += d[k] * cam.m[j][k];  // view.m[k][j] = view_inverse.m[j][k] for a rotation
      }
    }
    view[2] = -view[2];
    worst_sun = std::max(worst_sun, AngleDegrees(ag::ToView(dir, rows), {float(view[0]), float(view[1]), float(view[2])}));
  }
  Check(worst_axes < 0.001, Num("the camera's right, up and forward axes map to (1,0,0), (0,1,0), (0,0,1): worst %.5f degrees", worst_axes));
  Check(worst_sun < 0.001, Num("the rows turn a world direction into view space as ao.cpp FillPush turns the sun's: worst %.5f degrees", worst_sun));

  // the rotation difference: the position is not in it, a turn is
  {
    Camera a = MakeCamera(rng);
    Camera b = a;
    for (int i = 0; i < 3; ++i) b.m[3][i] += 40.0;  // the car drove 40 m
    Check(ag::RotationDifference(a.m, b.m) == 0.0, "a camera that only moved has no rotation difference");
    // turn the camera 3 degrees about its up axis: right' = right cos + back sin ... (rows 0 and 2 mix)
    const double t = 3.0 * 3.14159265358979323846 / 180.0;
    Camera c = a;
    for (int i = 0; i < 3; ++i) {
      c.m[0][i] = a.m[0][i] * std::cos(t) + a.m[2][i] * std::sin(t);
      c.m[2][i] = -a.m[0][i] * std::sin(t) + a.m[2][i] * std::cos(t);
    }
    const double turned = ag::RotationDifference(a.m, c.m);
    Check(turned > 0.02 && turned < 0.06, Num("a turn of 3 degrees is a rotation difference of %.4f (the limit kPoseStaleDifference is %.3f)", turned, ag::kPoseStaleDifference));
    Check(std::fabs(ag::kPoseStaleDifference - std::sin(t)) < 0.003, "kPoseStaleDifference is the sine of 3 degrees");
  }

  // refused matrices
  Camera cam = MakeCamera(rng);
  ag::Rows rows;
  cam.m[1][1] = 3.0;
  Check(!ag::RowsFromViewInverse(cam.m, &rows), "a row that is not a unit axis is refused");
  cam = MakeCamera(rng);
  cam.m[0][2] = std::nan("");
  Check(!ag::RowsFromViewInverse(cam.m, &rows), "a NaN entry is refused");
}

// ---------------------------------------------------------------------------
// a plane seen through a camera: the depth's normal and the G-buffer's agree
// ---------------------------------------------------------------------------

// ao_common.hlsli AoViewPos, AoNormalFromImage's neighbour rule, on a function of the depth.
struct Lens {
  float tan_x = 0.6f, tan_y = 0.3375f;  // square pixels (the occlusion's slice directions assume them)
  float w = 640.0f, h = 360.0f;
};
gb::Vec3 ViewPos(const Lens& lens, float px, float py, float t) {
  const float u = px / lens.w, v = py / lens.h;
  return {(u * 2.0f - 1.0f) * lens.tan_x * t, (1.0f - v * 2.0f) * lens.tan_y * t, t};
}
template <typename Depth>
gb::Vec3 DepthNormal(const Lens& lens, Depth depth, int px, int py) {
  const float tc = depth(px, py);
  const gb::Vec3 pc = ViewPos(lens, px + 0.5f, py + 0.5f, tc);
  const float tl = depth(px - 1, py), tr = depth(px + 1, py), tt = depth(px, py - 1), tb = depth(px, py + 1);
  const gb::Vec3 h = std::fabs(tl - tc) < std::fabs(tr - tc) ? pc - ViewPos(lens, px - 1 + 0.5f, py + 0.5f, tl) : ViewPos(lens, px + 1 + 0.5f, py + 0.5f, tr) - pc;
  const gb::Vec3 v = std::fabs(tt - tc) < std::fabs(tb - tc) ? ViewPos(lens, px + 0.5f, py - 1 + 0.5f, tt) - pc : pc - ViewPos(lens, px + 0.5f, py + 1 + 0.5f, tb);
  const gb::Vec3 n = gb::Cross(v, h);
  const float len = gb::Length(n);
  return len > 1e-20f ? n * (1.0f / len) : gb::Vec3{0, 0, -1};
}

void PlaneChecks() {
  Lcg rng;
  const Lens lens;
  double worst = 0.0;
  int planes = 0, mismatched = 0;
  for (int i = 0; i < 400; ++i) {
    const Camera cam = MakeCamera(rng);
    ag::Rows rows;
    if (!ag::RowsFromViewInverse(cam.m, &rows)) continue;
    // a world plane in front of the camera, its normal turned to the camera
    gb::Vec3 nw = rng.Direction();
    const gb::Vec3 fwd = V(cam.forward);
    const gb::Vec3 pos = V(cam.position);
    const gb::Vec3 p0 = pos + fwd * rng.Range(5.0f, 40.0f) + V(cam.right) * rng.Range(-3.0f, 3.0f) + V(cam.up) * rng.Range(-3.0f, 3.0f);
    if (gb::Dot(nw, fwd) > 0.0f) nw = nw * -1.0f;
    gb::Vec3 nv = ag::ToView(nw, rows);              // the G-buffer's way
    const gb::Vec3 p0v = ag::ToView(p0 - pos, rows);
    const gb::Vec3 ray_here = ViewPos(lens, 300.5f, 200.5f, 1.0f);
    if (gb::Dot(nv, ray_here) > 0.0f) {              // the face the camera sees through that pixel
      nw = nw * -1.0f;
      nv = nv * -1.0f;
    }
    if (gb::Dot(nv, gb::Normalize(ray_here)) > -0.2f) continue;  // not nearly edge on to the view
    const auto depth = [&](int px, int py) {
      // the view ray of the pixel centre meets the plane
      const gb::Vec3 d = ViewPos(lens, px + 0.5f, py + 0.5f, 1.0f);
      return gb::Dot(nv, p0v) / gb::Dot(nv, d);
    };
    if (depth(300, 200) < 1.0f || depth(299, 200) < 1.0f || depth(301, 200) < 1.0f || depth(300, 199) < 1.0f || depth(300, 201) < 1.0f) continue;  // the plane meets the ray behind the camera
    ++planes;
    const gb::Vec3 from_depth = DepthNormal(lens, depth, 300, 200);
    const double angle = AngleDegrees(from_depth, nv);
    worst = std::max(worst, angle);
    if (angle > 0.05) ++mismatched;
    // the pick: the texel the shader would hold for the world normal, at that pixel
    const gb::Rt1Texel texel = gb::Rt1Pack(nw);
    const gb::Vec3 pc = ViewPos(lens, 300.5f, 200.5f, depth(300, 200));
    const ag::Pick pick = ag::PickViewNormal(gb::Rt1Load(texel), pc, rows);
    Check(pick.taken, "a plane's normal facing the camera is taken");
    if (pick.taken) {
      worst = std::max(worst, AngleDegrees(pick.normal, nv));
    }
  }
  Check(planes > 200, Num("planes tested: %.0f", planes));
  Check(mismatched == 0 && worst < 0.05,
        Num("the depth's normal of a plane through a synthetic camera and the G-buffer's world normal turned into view space agree (worst %.4f degrees, %.0f planes off)", worst, mismatched));
}

// ---------------------------------------------------------------------------
// the pick of a pixel's normal
// ---------------------------------------------------------------------------
void PickChecks() {
  Lcg rng;
  const ag::Rows rows;  // identity: view space is the world's
  const gb::Vec3 pc{1.0f, 2.0f, 20.0f};
  const gb::Vec3 to_camera = gb::Normalize(pc * -1.0f);
  // no data
  Check(!ag::PickViewNormal({0.0f, 0.0f}, pc, rows).taken, "a texel that holds no data is not taken");
  // facing the camera
  gb::Vec3 n = to_camera;
  const ag::Pick facing = ag::PickViewNormal(gb::Rt1Load(gb::Rt1Pack(n)), pc, rows);
  Check(facing.taken && AngleDegrees(facing.normal, n) < 0.01, "a normal that faces the camera is taken as it is");
  // away by more than the limit
  const gb::Vec3 away = to_camera * -1.0f;
  Check(!ag::PickViewNormal(gb::Rt1Load(gb::Rt1Pack(away)), pc, rows).taken, "a normal that faces away from the camera is not taken");
  // a grazing one just past the limit (cosine -0.2): taken, moved to the minimum cosine, unit length
  const gb::Vec3 side = gb::Normalize(gb::Cross(to_camera, {0, 1, 0}));
  gb::Vec3 grazing = gb::Normalize(to_camera * -0.2f + side * 0.9798f);
  const ag::Pick graze = ag::PickViewNormal(gb::Rt1Load(gb::Rt1Pack(grazing)), pc, rows);
  Check(graze.taken, "a normal that faces away by a little (cosine -0.2) is taken");
  if (graze.taken) {
    Check(std::fabs(gb::Length(graze.normal) - 1.0f) < 1e-5f, "... as a unit vector");
    Check(gb::Dot(graze.normal, to_camera) >= ag::kMinFacing - 1e-4f, Num("... that faces the camera again (cosine %.4f, minimum %.2f)", gb::Dot(graze.normal, to_camera), ag::kMinFacing));
  }
  // just beyond the limit
  grazing = gb::Normalize(to_camera * -0.3f + side * 0.9539f);
  Check(!ag::PickViewNormal(gb::Rt1Load(gb::Rt1Pack(grazing)), pc, rows).taken, "a normal that faces away by more than the limit (cosine -0.3) is not taken");
  // the rows are used: a world normal that faces away in view space is rejected, one that faces the camera after the turn is taken
  ag::Rows turned;  // a half turn about y: x -> -x, z -> -z
  turned.x[0] = -1.0f;
  turned.z[2] = -1.0f;
  const gb::Vec3 world_n{-to_camera.x, to_camera.y, -to_camera.z};  // turns into to_camera
  const ag::Pick turned_pick = ag::PickViewNormal(gb::Rt1Load(gb::Rt1Pack(world_n)), pc, turned);
  Check(turned_pick.taken && AngleDegrees(turned_pick.normal, to_camera) < 0.01, "the camera's rows turn the world normal before the test");
  // random directions: whatever is taken faces the camera and is unit
  int taken = 0;
  bool all_face = true, all_unit = true;
  for (int i = 0; i < 20000; ++i) {
    const gb::Vec3 w = rng.Direction();
    const gb::Vec3 at{rng.Range(-30.0f, 30.0f), rng.Range(-15.0f, 15.0f), rng.Range(2.0f, 100.0f)};
    const ag::Pick p = ag::PickViewNormal(gb::Rt1Load(gb::Rt1Pack(w)), at, rows);
    if (p.taken) {
      ++taken;
      if (gb::Dot(p.normal, gb::Normalize(at * -1.0f)) < ag::kMinFacing - 1e-4f) all_face = false;
      if (std::fabs(gb::Length(p.normal) - 1.0f) > 1e-4f) all_unit = false;
    }
  }
  Check(all_face && all_unit, "every normal that is taken faces the camera (cosine at least the minimum) and is a unit vector");
  Check(taken > 9000 && taken < 14000, Num("about half of random directions are taken (%.0f of 20000)", taken));
}

// ---------------------------------------------------------------------------
// a pane over a room: the plane's texel under a blended draw that writes depth holds the normal of what is behind the pane
// ---------------------------------------------------------------------------
// A shop front's window and a car's glass draw blended and write depth: the pixel has the pane's depth, and the draw leaves RT1 as the opaque draw behind it wrote it (the floor, the
// wall, the seat). Taking that normal with the pane's depth made the occlusion black over the whole pane in the pause menu and the photo mode (the views that always take the plane).
void PaneChecks() {
  const Lens lens;
  // The case as measured: a pane facing the camera 6 m away, the room's floor (world up) in the plane's texel. The old pick takes the floor's normal; the pixel's normal must be the pane's.
  {
    const ag::Rows rows;  // identity: view space is the world's
    const auto depth = [&](int px, int py) {
      const gb::Vec3 d = ViewPos(lens, px + 0.5f, py + 0.5f, 1.0f);
      return 6.0f / d.z;  // the plane z = 6, normal (0, 0, -1)
    };
    const gb::Vec3 pane = DepthNormal(lens, depth, 300, 200);
    Check(AngleDegrees(pane, {0, 0, -1}) < 0.05, "the depth's normal of the pane faces the camera");
    const gb::Vec3 pc = ViewPos(lens, 300.5f, 200.5f, depth(300, 200));
    const gb::Vec2 floor_texel = gb::Rt1Load(gb::Rt1Pack({0, 1, 0}));
    Check(ag::PickViewNormal(floor_texel, pc, rows).taken, "the plane's pick alone takes the floor's normal under the pane (what made the pane black)");
    bool from_plane = true;
    const gb::Vec3 chosen = ag::ChooseViewNormal(floor_texel, pc, rows, pane, &from_plane);
    Check(!from_plane && AngleDegrees(chosen, pane) < 0.05, Num("the pixel takes the pane's normal, not the floor's (%.3f degrees from the pane's)", AngleDegrees(chosen, pane)));
    // the ceiling behind a pane, a wall turned 60 degrees, and the pane's own normal
    ag::ChooseViewNormal(gb::Rt1Load(gb::Rt1Pack({0, -1, 0})), pc, rows, pane, &from_plane);
    Check(!from_plane, "the ceiling's normal is not taken either");
    const gb::Vec3 turned60 = gb::Normalize({std::sin(1.0472f), 0.0f, -std::cos(1.0472f)});
    ag::ChooseViewNormal(gb::Rt1Load(gb::Rt1Pack(turned60)), pc, rows, pane, &from_plane);
    Check(!from_plane, "a wall turned 60 degrees from the pane is not taken");
    const gb::Vec3 turned30 = gb::Normalize({std::sin(0.5236f), 0.0f, -std::cos(0.5236f)});
    const gb::Vec3 mapped = ag::ChooseViewNormal(gb::Rt1Load(gb::Rt1Pack(turned30)), pc, rows, pane, &from_plane);
    Check(from_plane && AngleDegrees(mapped, turned30) < 0.01, "a normal 30 degrees from the depth's (a mapped or smooth surface) is taken as it is");
    ag::ChooseViewNormal(gb::Rt1Load(gb::Rt1Pack({0, 0, -1})), pc, rows, pane, &from_plane);
    Check(from_plane, "the surface's own normal is taken");
    ag::ChooseViewNormal({0.0f, 0.0f}, pc, rows, pane, &from_plane);
    Check(!from_plane, "a texel with no data is still the depth's");
    const float nan = std::nanf("");
    ag::ChooseViewNormal(floor_texel, pc, rows, {nan, nan, nan}, &from_plane);
    Check(!from_plane, "a depth normal that is not a number takes nothing from the plane");
  }
  // Planes through random cameras: the texel holds the plane's own normal turned by an angle about an axis in the plane.
  Lcg rng;
  const float angles[] = {0.0f, 15.0f, 30.0f, 40.0f, 50.0f, 65.0f, 90.0f, 120.0f};
  // the angle the rule's cosine allows (31.8 degrees at 0.85), and 0.1 for the octahedral code's and the turn's rounding
  const double agree_limit = std::acos(double(ag::kAgreeCos)) * 180.0 / 3.14159265358979323846 + 0.1;
  int panes = 0, own_taken = 0, near_taken = 0, near_total = 0, far_total = 0, far_taken = 0, far_wrong = 0, agreeing_wrong = 0;
  for (int i = 0; i < 600; ++i) {
    const Camera cam = MakeCamera(rng);
    ag::Rows rows;
    if (!ag::RowsFromViewInverse(cam.m, &rows)) continue;
    const gb::Vec3 fwd = V(cam.forward), pos = V(cam.position);
    const gb::Vec3 p0 = pos + fwd * rng.Range(5.0f, 40.0f) + V(cam.right) * rng.Range(-3.0f, 3.0f) + V(cam.up) * rng.Range(-3.0f, 3.0f);
    gb::Vec3 nw = rng.Direction();
    if (gb::Dot(nw, fwd) > 0.0f) nw = nw * -1.0f;
    gb::Vec3 nv = ag::ToView(nw, rows);
    const gb::Vec3 p0v = ag::ToView(p0 - pos, rows);
    const gb::Vec3 ray_here = ViewPos(lens, 300.5f, 200.5f, 1.0f);
    if (gb::Dot(nv, ray_here) > 0.0f) {
      nw = nw * -1.0f;
      nv = nv * -1.0f;
    }
    if (gb::Dot(nv, gb::Normalize(ray_here)) > -0.5f) continue;  // a pane seen no more than 60 degrees off its normal
    const auto depth = [&](int px, int py) {
      const gb::Vec3 d = ViewPos(lens, px + 0.5f, py + 0.5f, 1.0f);
      return gb::Dot(nv, p0v) / gb::Dot(nv, d);
    };
    if (depth(300, 200) < 1.0f || depth(299, 200) < 1.0f || depth(301, 200) < 1.0f || depth(300, 199) < 1.0f || depth(300, 201) < 1.0f) continue;
    ++panes;
    const gb::Vec3 from_depth = DepthNormal(lens, depth, 300, 200);
    const gb::Vec3 pc = ViewPos(lens, 300.5f, 200.5f, depth(300, 200));
    // an axis in the plane
    gb::Vec3 axis = gb::Cross(nw, rng.Direction());
    if (gb::Length(axis) < 0.1f) continue;
    axis = gb::Normalize(axis);
    for (float degrees : angles) {
      const float a = degrees * 3.14159265f / 180.0f;
      // Rodrigues: nw turned about `axis` (perpendicular to it) by a
      const gb::Vec3 behind = gb::Normalize(nw * std::cos(a) + gb::Cross(axis, nw) * std::sin(a));
      const gb::Vec2 texel = gb::Rt1Load(gb::Rt1Pack(behind));
      bool from_plane = false;
      const gb::Vec3 chosen = ag::ChooseViewNormal(texel, pc, rows, from_depth, &from_plane);
      const bool picked = ag::PickViewNormal(texel, pc, rows).taken;
      if (from_plane) {
        // whatever the plane gives agrees with the depth's normal
        if (AngleDegrees(chosen, from_depth) > agree_limit) ++agreeing_wrong;
      } else if (AngleDegrees(chosen, from_depth) > 0.05) {
        ++far_wrong;  // not the plane's and not the depth's
      }
      if (degrees == 0.0f && from_plane) ++own_taken;
      if (degrees <= 30.0f) {
        ++near_total;
        near_taken += from_plane ? 1 : 0;
      } else if (degrees >= 65.0f) {
        ++far_total;
        far_taken += (from_plane && picked) ? 1 : 0;
      }
    }
  }
  Check(panes > 150, Num("panes tested: %.0f", panes));
  Check(own_taken == panes, Num("a pane's own normal is always taken (%.0f of %.0f)", own_taken, panes));
  Check(near_taken * 100 >= near_total * 99, Num("a normal within 30 degrees of the depth's is taken (%.0f of %.0f)", near_taken, near_total));
  Check(far_taken == 0 && far_total > 0, Num("a normal 65 degrees or more from the depth's is never taken (%.0f of %.0f taken)", far_taken, far_total));
  Check(agreeing_wrong == 0 && far_wrong == 0, Num("the pixel's normal is the plane's within %.1f degrees of the depth's, else the depth's (%.0f and %.0f off)", agree_limit, agreeing_wrong, far_wrong));
}

// ---------------------------------------------------------------------------
// the depth's low bits and the half size source
// ---------------------------------------------------------------------------
void DepthBitChecks() {
  Lcg rng;
  bool vehicle_kept = true, source_kept = true, round_trip = true, small = true;
  double worst_relative = 0.0;
  for (int i = 0; i < 100000; ++i) {
    const float depth = rng.Range(0.1f, 5000.0f);
    const bool vehicle = rng.Next() < 0.5f;
    const uint32_t index = uint32_t(rng.Next() * 3.999f);
    const float marked = ag::SetVehicleBit(depth, vehicle);
    const float both = ag::SetSource(marked, index);
    if (ag::IsVehicle(both) != vehicle) vehicle_kept = false;
    if (ag::SourceOf(both) != index) round_trip = false;
    // setting the vehicle bit again keeps the source
    if (ag::SourceOf(ag::SetVehicleBit(both, !vehicle)) != index) source_kept = false;
    const double relative = std::fabs(double(both) - double(depth)) / double(depth);
    worst_relative = std::max(worst_relative, relative);
    if (relative > 1e-6) small = false;
  }
  Check(vehicle_kept, "the vehicle bit survives the source bits");
  Check(round_trip, "the source index (0 to 3) round trips");
  Check(source_kept, "the source index survives a new vehicle bit");
  Check(small, Num("three low bits change a depth by under 1e-6 of it (worst %.2e)", worst_relative));
  // the HLSL's: the same bits
  bool same = true;
  for (int i = 0; i < 20000; ++i) {
    const float depth = rng.Range(0.1f, 5000.0f);
    const uint32_t index = uint32_t(rng.Next() * 3.999f);
    if (hlsl_shim::AoGbSetSource(depth, index) != ag::SetSource(depth, index) || hlsl_shim::AoGbSourceOf(ag::SetSource(depth, index)) != ag::SourceOf(ag::SetSource(depth, index))) same = false;
  }
  Check(same, "ao_gbuffer_normal.hlsli: AoGbSetSource / AoGbSourceOf give the twin's bits");

  // SourcePixel
  const ag::Pixel last{99, 49};
  Check(ag::SourcePixel({10, 7}, false, 3, last) == ag::Pixel{10, 7}, "full size: the pixel itself");
  Check(ag::SourcePixel({10, 7}, true, 0, last) == ag::Pixel{20, 14}, "half size, index 0: the block's top left");
  Check(ag::SourcePixel({10, 7}, true, 1, last) == ag::Pixel{21, 14}, "half size, index 1: top right");
  Check(ag::SourcePixel({10, 7}, true, 2, last) == ag::Pixel{20, 15}, "half size, index 2: bottom left");
  Check(ag::SourcePixel({10, 7}, true, 3, last) == ag::Pixel{21, 15}, "half size, index 3: bottom right");
  Check(ag::SourcePixel({49, 24}, true, 3, last) == ag::Pixel{99, 49}, "half size: the last block's bottom right is the last pixel");
  Check(ag::SourcePixel({49, 24}, true, 1, {98, 48}) == ag::Pixel{98, 48}, "half size: a block past an odd plane's edge is kept inside it, as the depth pass keeps it");
}

// ---------------------------------------------------------------------------
// the facing of a sample's surface
// ---------------------------------------------------------------------------
void FacingChecks() {
  Lcg rng;
  const Lens lens;
  double worst = 0.0;
  int tested = 0;
  for (int i = 0; i < 20000; ++i) {
    // the pixel's own view position and a slice: the slice plane contains the camera and the screen line through the pixel
    const float px = rng.Range(50.0f, 590.0f), py = rng.Range(50.0f, 310.0f);
    const float angle = rng.Range(0.0f, 3.1415926f);
    const gb::Vec2 screen_dir{std::cos(angle), std::sin(angle)};
    const float t_pixel = rng.Range(3.0f, 60.0f);
    const gb::Vec3 pc = ViewPos(lens, px, py, t_pixel);
    const gb::Vec3 view_vec = gb::Normalize(pc * -1.0f);
    const gb::Vec3 dir_view{screen_dir.x, -screen_dir.y, 0.0f};
    const gb::Vec3 ortho = dir_view - view_vec * gb::Dot(dir_view, view_vec);
    const gb::Vec3 axis = gb::Normalize(gb::Cross(ortho, view_vec));
    // a surface plane: a normal facing the camera-ish, through a point in the slice
    const float shift = rng.Range(2.0f, 12.0f);
    const gb::Vec3 sample_pixel{px + screen_dir.x * shift, py + screen_dir.y * shift, 0.0f};
    // the sample's view ray lies in the slice plane; the surface meets it where
    gb::Vec3 n = rng.Direction();
    const gb::Vec3 ray1 = ViewPos(lens, sample_pixel.x, sample_pixel.y, 1.0f);
    const gb::Vec3 ray2 = ViewPos(lens, sample_pixel.x + screen_dir.x, sample_pixel.y + screen_dir.y, 1.0f);
    const gb::Vec3 anchor = ray1 * rng.Range(3.0f, 60.0f);
    const float d1 = gb::Dot(n, ray1), d2 = gb::Dot(n, ray2);
    if (std::fabs(d1) < 0.1f || std::fabs(d2) < 0.1f) continue;
    const float t1 = gb::Dot(n, anchor) / d1, t2 = gb::Dot(n, anchor) / d2;
    if (t1 < 1.0f || t2 < 1.0f) continue;
    const gb::Vec3 sp = ray1 * t1, sp2 = ray2 * t2;
    if (gb::Dot(n, gb::Normalize(sp)) > 0.0f) n = n * -1.0f;  // the surface faces the camera
    const gb::Vec3 delta = sp - pc;
    const float dist = gb::Length(delta);
    if (dist < 0.2f) continue;
    const gb::Vec3 dir = delta * (1.0f / dist);
    // the tangent is the profile's direction only when the surface cuts the slice plane across: skip a surface almost parallel to it
    const gb::Vec3 in_plane = n - axis * gb::Dot(n, axis);
    if (gb::Length(in_plane) < 0.2f) continue;
    const float from_normal = ag::FacingFromNormal(n, axis, sp, dir);
    const float from_tangent = ag::FacingFromTangent(sp, sp2, axis, dir);
    ++tested;
    worst = std::max(worst, double(std::fabs(from_normal - from_tangent)));
    // the HLSL's
    const hlsl_shim::float3 hn(n.x, n.y, n.z), ha(axis.x, axis.y, axis.z), hs(sp.x, sp.y, sp.z), hd(dir.x, dir.y, dir.z);
    const float shader = hlsl_shim::AoGbFacingFromNormal(hn, ha, hs, hd);
    if (std::fabs(shader - from_normal) > 1e-5f) {
      Check(false, "ao_gbuffer_normal.hlsli AoGbFacingFromNormal differs from the twin");
      break;
    }
  }
  Check(tested > 5000, Num("surfaces tested for the facing: %.0f", tested));
  Check(worst < 2e-3, Num("the facing from the surface's normal equals the depth's way (tangent one texel on, cross product) on planes: worst difference %.5f", worst));

  // degenerate: the slice plane parallel to the surface: no profile, taken to face the pixel
  Check(ag::FacingFromNormal({0, 0, -1}, {0, 0, 1}, {0, 0, 10}, {0, 0, 1}) == 1.0f, "a surface parallel to the slice plane faces the pixel (no profile)");
  // a surface that faces away from the pixel gets 0, one that faces it gets 1
  const gb::Vec3 axis{0, 1, 0};
  // the wall's face looks along -x, its sample at x = 5 (z = 10 in front of the camera)
  Check(ag::FacingFromNormal({-1, 0, 0}, axis, {5, 0, 10}, gb::Normalize({1, 0, 0})) > 0.99f, "a wall that looks at the pixel (the pixel to its left, the sample on the wall to the pixel's right) gets the whole weight");
  Check(ag::FacingFromNormal({-1, 0, 0}, axis, {5, 0, 10}, gb::Normalize({-1, 0, 1})) == 0.0f, "a wall turned from the pixel (the sample is to the pixel's left, the wall's face looks further left) gets none");
}

// ---------------------------------------------------------------------------
// the HLSL's pick against the twin
// ---------------------------------------------------------------------------
void ShaderChecks() {
  Check(hlsl_shim::kAoGbRejectFacing == ag::kRejectFacing && hlsl_shim::kAoGbMinFacing == ag::kMinFacing, "the .hlsli's two constants are the header's");
  Check(hlsl_shim::kAoGbAgreeCos == ag::kAgreeCos, "the .hlsli's agreement cosine is the header's");
  {
    Lcg agree_rng;
    int disagree = 0;
    for (int i = 0; i < 100000; ++i) {
      const gb::Vec3 a = agree_rng.Direction(), b = agree_rng.Direction();
      const float cosine = i % 4 == 0 ? ag::kAgreeCos : agree_rng.Range(-1.0f, 1.0f);
      const bool shader = hlsl_shim::AoGbAgrees(hlsl_shim::float3(a.x, a.y, a.z), hlsl_shim::float3(b.x, b.y, b.z), cosine);
      if (shader != ag::NormalsAgree(a, b, cosine)) ++disagree;
    }
    Check(disagree == 0, Num("ao_gbuffer_normal.hlsli AoGbAgrees is the twin's rule (%.0f of 100000 differ)", disagree));
  }
  Lcg rng;
  int compared = 0, different = 0;
  double worst = 0.0;
  for (int i = 0; i < 100000; ++i) {
    const Camera cam = MakeCamera(rng);
    ag::Rows rows;
    if (!ag::RowsFromViewInverse(cam.m, &rows)) continue;
    const gb::Vec3 w = rng.Direction();
    const gb::Vec3 pc{rng.Range(-40.0f, 40.0f), rng.Range(-20.0f, 20.0f), rng.Range(1.0f, 200.0f)};
    // one in 12 is a texel with no data
    const gb::Rt1Texel texel = rng.Next() < 0.08f ? gb::Rt1Texel{0, 0} : gb::Rt1Pack(w);
    const gb::Vec2 load = gb::Rt1Load(texel);
    const ag::Pick twin = ag::PickViewNormal(load, pc, rows);
    const hlsl_shim::float4 got = hlsl_shim::AoGbViewNormal(hlsl_shim::float2(load.x, load.y), hlsl_shim::float3(pc.x, pc.y, pc.z), hlsl_shim::float3(rows.x[0], rows.x[1], rows.x[2]),
                                                            hlsl_shim::float3(rows.y[0], rows.y[1], rows.y[2]), hlsl_shim::float3(rows.z[0], rows.z[1], rows.z[2]));
    ++compared;
    if ((got.w > 0.5f) != twin.taken) {
      ++different;
      continue;
    }
    if (twin.taken) {
      worst = std::max(worst, AngleDegrees({got.x, got.y, got.z}, twin.normal));
    }
  }
  Check(different == 0, Num("ao_gbuffer_normal.hlsli AoGbViewNormal takes the same pixels as the twin (%.0f of %.0f differ)", different, compared));
  Check(worst < 0.001, Num("... and gives the same normal (worst %.5f degrees)", worst));
}

// ---------------------------------------------------------------------------
// the whole choice of the normal pass, as the shader's text makes it (ao_normal_ps.hlsl calls AoGbChooseNormal and nothing else of the choice)
// ---------------------------------------------------------------------------
hlsl_shim::float3 H3(gb::Vec3 v) { return hlsl_shim::float3(v.x, v.y, v.z); }
gb::Vec3 G3(hlsl_shim::float3 v) { return {v.x, v.y, v.z}; }

// What the shader text gives a pixel: the .hlsli's function itself, compiled as C++.
gb::Vec3 ShaderChoice(bool sky, bool border, gb::Vec2 rt1, gb::Vec3 pc, const ag::Rows& rows, gb::Vec3 depth_normal, float cosine, bool skin = false) {
  return G3(hlsl_shim::AoGbChooseNormal(sky, border, hlsl_shim::float2(rt1.x, rt1.y), H3(pc), hlsl_shim::float3(rows.x[0], rows.x[1], rows.x[2]),
                                        hlsl_shim::float3(rows.y[0], rows.y[1], rows.y[2]), hlsl_shim::float3(rows.z[0], rows.z[1], rows.z[2]), H3(depth_normal), cosine, skin));
}

void ChooseChecks() {
  const Lens lens;
  const ag::Rows rows;  // identity: view space is the world's
  const auto depth = [&](int px, int py) {
    const gb::Vec3 d = ViewPos(lens, px + 0.5f, py + 0.5f, 1.0f);
    return 6.0f / d.z;
  };
  const gb::Vec3 pane = DepthNormal(lens, depth, 300, 200);
  const gb::Vec3 pc = ViewPos(lens, 300.5f, 200.5f, depth(300, 200));
  const gb::Vec2 floor_texel = gb::Rt1Load(gb::Rt1Pack({0, 1, 0}));
  const gb::Vec2 own_texel = gb::Rt1Load(gb::Rt1Pack({0, 0, -1}));
  const gb::Vec3 turned30 = gb::Normalize({std::sin(0.5236f), 0.0f, -std::cos(0.5236f)});
  const gb::Vec2 mapped_texel = gb::Rt1Load(gb::Rt1Pack(turned30));
  const float cosine = ag::kAgreeCos;
  const gb::Vec3 up{0.0f, 0.0f, -1.0f};

  // the sky: nothing is read, whatever the texel and the depth's normal hold
  Check(AngleDegrees(ShaderChoice(true, false, floor_texel, pc, rows, pane, cosine), up) < 0.001, "the shader's choice: the sky gets (0, 0, -1) whatever its texel holds");
  Check(AngleDegrees(ShaderChoice(true, true, mapped_texel, pc, rows, {0.0f, 1.0f, 0.0f}, cosine), up) < 0.001, "... on the edge too, and whatever the depth's normal is");
  // the pane: the floor behind it is not its surface; the shader takes the depth's normal
  Check(AngleDegrees(ShaderChoice(false, false, floor_texel, pc, rows, pane, cosine), pane) < 0.001, "the shader's choice: a pane over a floor takes the depth's normal (the floor's is refused)");
  // agreeing
  Check(AngleDegrees(ShaderChoice(false, false, mapped_texel, pc, rows, pane, cosine), turned30) < 0.01, "the shader's choice: a normal 30 degrees from the depth's is the plane's");
  Check(AngleDegrees(ShaderChoice(false, false, own_texel, pc, rows, pane, cosine), up) < 0.01, "the shader's choice: the surface's own normal is the plane's");
  // the cosine decides: the same texel is refused at 0.9 (30 degrees is cosine 0.866) and kept at 0.85, and -1 keeps every normal the plane has
  Check(AngleDegrees(ShaderChoice(false, false, mapped_texel, pc, rows, pane, 0.9f), pane) < 0.001, "the shader's choice: a stricter cosine (0.9) refuses a normal 30 degrees away");
  Check(AngleDegrees(ShaderChoice(false, false, mapped_texel, pc, rows, pane, 0.85f), turned30) < 0.01, "... 0.85 keeps it");
  // the floor's normal as the plane gives it (a normal that faces across the view is turned a little towards the camera: kMinFacing)
  const gb::Vec3 floor_view = ag::PickViewNormal(floor_texel, pc, rows).normal;
  Check(AngleDegrees(ShaderChoice(false, false, floor_texel, pc, rows, pane, -1.0f), floor_view) < 0.001, "... and -1 keeps the floor's too (the choice as it was before the check)");
  // no data: the depth's
  Check(AngleDegrees(ShaderChoice(false, false, {0.0f, 0.0f}, pc, rows, pane, cosine), pane) < 0.001, "the shader's choice: a texel with no data takes the depth's normal");
  // the image's edge: the depth's normal there is the placeholder, so a normal of the plane is kept without the check, and a texel with no data still takes the depth's
  Check(AngleDegrees(ShaderChoice(false, true, floor_texel, pc, rows, {0.0f, 0.0f, -1.0f}, cosine), floor_view) < 0.001, "the shader's choice: on the image's edge the plane's normal is kept against the placeholder");
  Check(AngleDegrees(ShaderChoice(false, true, {0.0f, 0.0f}, pc, rows, {0.0f, 0.0f, -1.0f}, cosine), up) < 0.001, "... a texel with no data on the edge takes the depth's");
  Check(AngleDegrees(ShaderChoice(false, false, floor_texel, pc, rows, {0.0f, 0.0f, -1.0f}, cosine), up) < 0.001, "... and inside the image the same floor is refused");
  // which pixels are on the edge
  Check(hlsl_shim::AoGbOnBorder(0, 5, 100, 50) && hlsl_shim::AoGbOnBorder(5, 0, 100, 50) && hlsl_shim::AoGbOnBorder(99, 5, 100, 50) && hlsl_shim::AoGbOnBorder(5, 49, 100, 50) &&
            !hlsl_shim::AoGbOnBorder(1, 1, 100, 50) && !hlsl_shim::AoGbOnBorder(98, 48, 100, 50),
        "ao_gbuffer_normal.hlsli AoGbOnBorder: the outer ring of the image only");

  // a character: the plane's share rises over the cosine in place of the cut (AoGbPlaneWeight)
  Check(hlsl_shim::kAoGbSkinBelow == ag::kSkinBelow && hlsl_shim::kAoGbSkinBlend == ag::kSkinBlend, "the .hlsli's skin band is the header's");
  const auto from_depth_angle = [&](float share_cosine) {
    // a plane normal at the given cosine from the depth's normal `up`
    const float s = std::sqrt(std::max(0.0f, 1.0f - share_cosine * share_cosine));
    return gb::Rt1Load(gb::Rt1Pack({s, 0.0f, -share_cosine}));
  };
  const gb::Vec3 pc_axis{0.0f, 0.0f, 6.0f};
  const float low = cosine - ag::kSkinBelow, high = low + ag::kSkinBlend;
  const auto skin_at = [&](float c) { return ShaderChoice(false, false, from_depth_angle(c), pc_axis, rows, up, cosine, true); };
  const auto other_at = [&](float c) { return ShaderChoice(false, false, from_depth_angle(c), pc_axis, rows, up, cosine, false); };
  const auto cos_up = [&](gb::Vec3 n) { return gb::Dot(n, up); };
  Check(std::fabs(cos_up(skin_at(high + 0.02f)) - (high + 0.02f)) < 0.001f, "skin above the band takes the plane's normal");
  Check(std::fabs(cos_up(skin_at(low - 0.02f)) - 1.0f) < 0.001f, "skin below the band takes the depth's");
  const float middle = cos_up(skin_at(low + 0.5f * ag::kSkinBlend));
  Check(middle > low + 0.5f * ag::kSkinBlend + 0.02f && middle < 0.999f, Num("skin inside the band is between the two (cosine to the depth's %.3f)", middle));
  Check(std::fabs(cos_up(other_at(high)) - 1.0f) < 0.001f, "the same pixel that is not skin keeps the depth's, as before");
  float last = 1.0f, biggest = 0.0f;
  for (float c = high + 0.01f; c > low - 0.01f; c -= 0.001f) {
    const float now = cos_up(skin_at(c));
    biggest = std::max(biggest, std::fabs(now - last) * (c < high ? 1.0f : 0.0f));
    last = now;
  }
  Check(biggest < 0.02f, Num("skin: no step anywhere in the band (largest change of the cosine a 0.001 step: %.4f)", biggest));

  // random: the shader's text against the twin, with and without sky and edge, at random cosines and with texels of every kind
  Lcg rng;
  int compared = 0, different = 0, sky_wrong = 0, kept = 0, refused = 0;
  for (int i = 0; i < 100000; ++i) {
    const Camera cam = MakeCamera(rng);
    ag::Rows random_rows;
    if (!ag::RowsFromViewInverse(cam.m, &random_rows)) continue;
    const gb::Vec3 w = rng.Direction();
    const gb::Vec3 position{rng.Range(-40.0f, 40.0f), rng.Range(-20.0f, 20.0f), rng.Range(1.0f, 200.0f)};
    const gb::Vec2 load = rng.Next() < 0.08f ? gb::Vec2{0.0f, 0.0f} : gb::Rt1Load(gb::Rt1Pack(w));
    // the depth's normal: a random direction, or near the plane's own (a surface and its depth agreeing)
    gb::Vec3 from_depth = rng.Direction();
    if (rng.Next() < 0.5f) {
      from_depth = gb::Normalize(ag::ToView(w, random_rows) + rng.Direction() * rng.Range(0.0f, 0.8f));
    }
    const bool sky = rng.Next() < 0.1f, border = rng.Next() < 0.1f, skin = rng.Next() < 0.3f;
    const float c = i % 3 == 0 ? ag::kAgreeCos : rng.Range(-1.0f, 1.0f);
    bool from_plane = false;
    const gb::Vec3 twin = ag::ChooseViewNormal(load, position, random_rows, from_depth, &from_plane, sky, border, c, skin);
    const gb::Vec3 shader = ShaderChoice(sky, border, load, position, random_rows, from_depth, c, skin);
    ++compared;
    if (AngleDegrees(shader, twin) > 0.001) ++different;
    if (sky && AngleDegrees(shader, up) > 0.001) ++sky_wrong;
    if (!sky) (from_plane ? kept : refused)++;
  }
  Check(different == 0, Num("ao_gbuffer_normal.hlsli AoGbChooseNormal gives the twin's normal in every pixel (%.0f of %.0f differ)", different, compared));
  Check(sky_wrong == 0, "... and (0, 0, -1) in every sky pixel");
  Check(kept > 5000 && refused > 5000, Num("... with both outcomes well represented (%.0f from the plane, %.0f from the depth)", kept, refused));
}

// ---------------------------------------------------------------------------
// the decisions
// ---------------------------------------------------------------------------
void TriggerCameraChecks() {
  namespace tp = mcla::gpu::temporal;
  const auto bank_for = [](const tp::Mat4& pose, double scale) {
    tp::Mat4 view;
    tp::Inverse(pose, &view);
    auto world = tp::Identity();
    world.m[0][0] = 2.0;
    world.m[3][0] = 20.0;
    tp::Mat4 lens;
    lens.m[0][0] = scale;
    lens.m[1][1] = scale * 16.0 / 9.0;
    lens.m[2][2] = -1.0001;
    lens.m[2][3] = -1.0;
    lens.m[3][2] = -0.20002;
    const auto clip = tp::Mul(tp::Mul(world, view), lens);
    std::array<float, 64> bank{};
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        bank[r * 4 + c] = float(world.m[r][c]);
        bank[32 + r * 4 + c] = float(clip.m[r][c]);
        bank[48 + r * 4 + c] = float(pose.m[r][c]);
      }
    }
    return bank;
  };
  auto turned = tp::Identity();
  turned.m[0][0] = turned.m[2][2] = 0.0;
  turned.m[0][2] = -1.0;
  turned.m[2][0] = 1.0;
  turned.m[3][0] = 6.0;
  const auto still_bank = bank_for(tp::Identity(), 1.0);
  const auto cut_bank = bank_for(turned, 1.25);
  const auto check_current = [&](uint64_t tail, const char* name) {
    ag::TriggerCameras cameras;
    cameras.Observe(0, 4, still_bank.data());
    for (uint64_t frame = 1; frame < tail; ++frame) {
      cameras.Observe(frame, 2, still_bank.data());
    }
    cameras.Observe(tail, 2, cut_bank.data());
    const auto* camera = cameras.Find(tail, 2);
    Check(camera && camera->position[0] == 6.0 && camera->forward[0] == -1.0 &&
              std::abs(camera->projection.m[0][0] - 1.25) < 1e-6, name);
  };
  check_current(2, "the pause camera in a play-sized tail cannot seed the resume");
  check_current(3, "a second play-sized pause camera does not delay recovery");
  check_current(1, "map, photo and garage exits need no previous play camera");
  ag::TriggerCameras cameras;
  cameras.Observe(0, 2, still_bank.data());
  Check(!cameras.Find(1, 2), "a main-view gap cannot reuse the earlier camera");
  cameras.Observe(2, 2, cut_bank.data());
  const auto* cut = cameras.Find(2, 2);
  Check(cut && cut->view.m[0][2] == 1.0 && cut->position[0] == 6.0,
        "a static tripod cut after a gap has the current view and ray origin");
  Check(!cameras.Find(2, 4), "another sample count cannot supply the trigger camera");
  cameras.Observe(3, 2, bank_for(turned, 1.5).data());
  const auto* lens = cameras.Find(3, 2);
  Check(lens && std::abs(lens->projection.m[0][0] - 1.5) < 1e-6,
        "a lens change is visible even when the pose does not move");
  auto bad = cut_bank;
  bad[32] = NAN;
  cameras.Observe(4, 2, bad.data());
  Check(!cameras.Find(4, 2), "a nonfinite projection cannot revive an earlier camera");

  float pose[16] = {};
  Check(!cameras.ViewInverse(5, 2, pose), "a reader before the main draw has no current pose");
  cameras.Observe(5, 2, still_bank.data());
  Check(cameras.ViewInverse(5, 2, pose) && pose[12] == 0.0f,
        "a reader after the main draw can read the pose before the AO resolve");
  if (cameras.NeedsObservation(5, 2, cut_bank.data() + 48)) {
    cameras.Observe(5, 2, cut_bank.data());
  }
  Check(cameras.ViewInverse(5, 2, pose) && pose[12] == 6.0f && pose[2] == -1.0f,
        "a second depth-writing camera in the same sample count replaces the first pose");
  cameras.Observe(5, 4, still_bank.data());
  Check(cameras.ViewInverse(5, 2, pose) && pose[12] == 6.0f &&
            cameras.ViewInverse(5, 4, pose) && pose[12] == 0.0f,
        "each reader gets the camera of its own main depth");
  Check(!cameras.ViewInverse(5, 0, pose) && !cameras.ViewInverse(6, 2, pose),
        "a non-main depth or a later update cannot read the pose");
}

void RuleChecks() {
  TriggerCameraChecks();
  // the camera's choice
  ag::CameraFacts f;
  Check(ag::ChooseCamera(f) == ag::Camera::kNone, "no camera at all: none");
  f.have_previous = true;
  Check(ag::ChooseCamera(f) == ag::Camera::kPrevious, "a last frame's camera and no bank: the last frame's");
  f.bank_present = true;
  f.bank_sane = true;
  f.bank_difference = 0.001;
  Check(ag::ChooseCamera(f) == ag::Camera::kPrevious, "an untrusted bank that equals the last frame's camera: the last frame's");
  f.bank_difference = 0.2;
  Check(ag::ChooseCamera(f) == ag::Camera::kStale, "an untrusted bank that differs by 0.2: stale (the camera may have turned, or the bank is not the camera)");
  f.bank_difference = ag::kPoseStaleDifference;
  Check(ag::ChooseCamera(f) == ag::Camera::kPrevious, "a difference at the limit is not stale");
  f.bank_trusted = true;
  f.bank_difference = 0.2;
  Check(ag::ChooseCamera(f) == ag::Camera::kVertexBank, "a trusted bank is the frame's own camera, whatever it differs by");
  f.bank_sane = false;
  Check(ag::ChooseCamera(f) == ag::Camera::kPrevious, "a trusted bank that is not a camera's matrix: the last frame's");
  f.have_previous = false;
  Check(ag::ChooseCamera(f) == ag::Camera::kNone, "... and none without a last frame's camera");

  // the frame's decision, in the order of the reasons
  ag::FrameFacts a;
  a.frame_has_normal = true;
  // The real frame (the first G-buffer run, 11-20): the sidecar is the guest's 1280 x 736 times 1.5 = 1920 x 1104, the depth target has its width, the picture (the resolve's rectangle) is 1920 x 1080.
  a.plane_width = a.target_width = a.render_width = 1920;
  a.plane_height = 1104;
  a.render_height = 1080;
  a.camera = ag::Camera::kPrevious;
  Check(ag::Decide(a) == ag::Why::kUsed, "everything there: the frame uses the plane");
  a.camera = ag::Camera::kVertexBank;
  Check(ag::Decide(a) == ag::Why::kUsed, "... with the frame's own camera too");
  auto without = [&](auto change) {
    ag::FrameFacts b = a;
    change(b);
    return ag::Decide(b);
  };
  Check(without([](ag::FrameFacts& b) { b.setting = false; }) == ag::Why::kSettingOff, "the setting off: kSettingOff");
  Check(without([](ag::FrameFacts& b) { b.gbuffer_present = false; }) == ag::Why::kNoGBuffer, "no G-buffer object: kNoGBuffer");
  Check(without([](ag::FrameFacts& b) { b.play_view = false; }) == ag::Why::kPauseView, "the pause world: kPauseView");
  Check(without([](ag::FrameFacts& b) { b.play_view = false; b.pause_fx = true; }) == ag::Why::kUsed,
        "admitted pause and photo frames can use the plane");
  Check(without([](ag::FrameFacts& b) { b.frame_has_normal = false; }) == ag::Why::kNoNormalPlane, "no published normal plane: kNoNormalPlane");
  Check(without([](ag::FrameFacts& b) { b.plane_width = 1280; b.render_width = 1280; }) == ag::Why::kSizeDiffers, "a plane of another width than the depth target's: kSizeDiffers");
  Check(without([](ag::FrameFacts& b) { b.target_width = 1280; }) == ag::Why::kSizeDiffers, "a plane made at the last scale (the depth target is another width now): kSizeDiffers");
  Check(without([](ag::FrameFacts& b) { b.plane_height = 720; }) == ag::Why::kSizeDiffers, "a plane shorter than the picture does not cover it: kSizeDiffers");
  Check(without([](ag::FrameFacts& b) { b.render_height = 1104; b.render_width = 1920; }) == ag::Why::kUsed, "a picture as big as the target is covered by the plane");
  Check(without([](ag::FrameFacts& b) { b.render_height = 1105; }) == ag::Why::kSizeDiffers, "a picture taller than the plane is not covered: kSizeDiffers");
  Check(without([](ag::FrameFacts& b) { b.render_width = 1921; }) == ag::Why::kSizeDiffers, "a picture wider than the plane is not covered: kSizeDiffers");
  Check(without([](ag::FrameFacts& b) { b.plane_height = 736; b.plane_width = b.target_width = 1280; b.render_width = 1280; b.render_height = 720; }) == ag::Why::kUsed,
        "720p: the plane is 1280 x 736 and the picture 1280 x 720 (the size every real frame has): used");
  Check(without([](ag::FrameFacts& b) { b.camera = ag::Camera::kNone; }) == ag::Why::kNoCamera, "no camera: kNoCamera");
  Check(without([](ag::FrameFacts& b) { b.camera = ag::Camera::kStale; }) == ag::Why::kCameraStale, "a stale camera: kCameraStale");
  Check(without([](ag::FrameFacts& b) { b.pipeline_ready = false; }) == ag::Why::kPipelinePending, "a pipeline still being made: kPipelinePending");
  Check(without([](ag::FrameFacts& b) { b.setting = false; b.frame_has_normal = false; }) == ag::Why::kSettingOff, "the setting is the first reason");
  for (uint32_t w = 0; w < uint32_t(ag::Why::kCount); ++w) {
    Check(std::strlen(ag::WhyName(ag::Why(w))) > 3, "every reason has a name");
  }

  // what the frame asks the G-buffer for
  Check(ag::PlanesWanted(true, true) == gb::PlaneBit(gb::kPlaneNormal), "the occlusion or the contact shadows on, the setting on: the normal plane");
  Check(ag::PlanesWanted(false, true) == 0u && ag::PlanesWanted(true, false) == 0u, "the setting off, or no effect on: nothing");
  const uint32_t material = gb::PlaneBit(gb::kPlaneMaterial);
  Check(ag::CharacterMarkPlanes(true, true, false) == material && ag::CharacterMarkPlanes(true, false, true) == material,
        "a car's sun shadow, from the map or traced, asks for the material plane, so that characters are marked");
  Check(ag::CharacterMarkPlanes(false, true, true) == 0u && ag::CharacterMarkPlanes(true, false, false) == 0u,
        "no contact shadows, or no car sun shadow: the material plane is not asked for");
  Check(ag::PlanesWanted(true, true) == gb::ConsumerPlanes(gb::Consumer::kAmbientOcclusion) && ag::BouncePlanesWanted(true, true) == gb::ConsumerPlanes(gb::Consumer::kBounceLight),
        "the occlusion's and the bounce light's wants are the auto policy's table (gbuffer_rules.h ConsumerPlanes)");
  Check(ag::BouncePlanesWanted(true, true) == gb::PlaneBit(gb::kPlaneNormal) && ag::BouncePlanesWanted(true, false) == 0u && ag::BouncePlanesWanted(false, true) == 0u,
        "the bounce light asks for the normal plane while it and the setting are on");
  // the plane the GBuffer then attaches: its plan, with the stage as it is (only a normal is written)
  const gb::FramePlan on = gb::PlanFrame(gb::Setting::kAuto, ag::PlanesWanted(true, true));
  Check(on.attached != 0u && (on.written & gb::PlaneBit(gb::kPlaneNormal)) != 0u, "the G-buffer makes the sidecar for that request (auto)");
  const gb::FramePlan off = gb::PlanFrame(gb::Setting::kAuto, ag::PlanesWanted(true, false));
  Check(off.attached == 0u, "... and none without it: no image, no draw changes");

  // the images
  const uint32_t w4 = 3840, h4 = 2160, wh = 1920, hh = 1080;
  const ag::Images none = ag::ImagesFor(false, wh, hh, w4, h4, true, true);
  Check(!none.ao && !none.full && none.bytes == 0, "no images while the frame does not use the plane");
  const ag::Images full_size = ag::ImagesFor(true, w4, h4, w4, h4, false, true);
  Check(full_size.ao && !full_size.full && full_size.bytes == uint64_t(w4) * h4 * 4, "traced at the picture's size: one image (33.2 MB at 4K)");
  const ag::Images split = ag::ImagesFor(true, wh, hh, w4, h4, true, true);
  Check(split.ao && split.full && split.bytes == uint64_t(wh) * hh * 4 + uint64_t(w4) * h4 * 4, "half size traced with the contact shadows at the picture's size: two images (8.3 + 33.2 MB at 4K)");
  const ag::Images half_only = ag::ImagesFor(true, wh, hh, w4, h4, false, true);
  Check(half_only.ao && !half_only.full && half_only.bytes == uint64_t(wh) * hh * 4, "half size without the contact shadows: the traced image alone (8.3 MB at 4K)");
  if (g_print) {
    std::printf("   normal images at 4K: one %.1f MiB, split %.1f MiB, half %.1f MiB; at 1080p one %.1f MiB\n", full_size.bytes / 1048576.0, split.bytes / 1048576.0, half_only.bytes / 1048576.0,
                ag::NormalBytes(1920, 1080) / 1048576.0);
  }

  // which image a consumer reads
  Check(ag::ContactReads(true) == ag::Which::kFull && ag::ContactReads(false) == ag::Which::kAo, "the contact shadows read the full size image when they have their own size, else the traced one");
  Check(ag::ApplyReads(true, true) == ag::Which::kFull, "the apply reads the full size image beside a half size trace with the contact shadows at the picture's size");
  Check(ag::ApplyReads(false, false) == ag::Which::kAo, "... the traced one where that is the picture's size");
  Check(ag::ApplyReads(false, true) == ag::Which::kNone, "... none where the trace is half size and nothing has a full size image: the depth's normal as before");
  Check(ag::WantNormals(false, true) && ag::WantNormals(true, false) && !ag::WantNormals(false, false),
        "contact shadows request shading normals independently of AO and the diagnostic");
  Check(ag::DirectApply(true, true, false, ag::ApplyReads(false, true)) &&
            !ag::DirectApply(true, true, false, ag::ApplyReads(true, true)) &&
            !ag::DirectApply(true, true, false, ag::ApplyReads(false, false)) &&
            !ag::DirectApply(true, false, false, ag::Which::kNone) && !ag::DirectApply(false, true, false, ag::Which::kNone) &&
            !ag::DirectApply(true, true, true, ag::Which::kNone),
        "only a half-size contact trace with a valid plane in the play view needs a direct full-resolution read");
  // Who reads which normal: every {play, pause} x {setting} x {contact} x {occlusion (and with it the bounce light)}.
  for (int bits = 0; bits < 16; ++bits) {
    const bool pause = (bits & 8) != 0, setting = (bits & 4) != 0, contact = (bits & 2) != 0, occlusion = (bits & 1) != 0;
    const bool normals = ag::OcclusionNormals(setting, pause);
    const bool image = (contact || occlusion) && ag::WantNormals(normals, contact);  // PlanNormals runs only where something is applied
    const bool occlusion_reads = image && occlusion && normals;
    const bool contact_reads = image && contact;
    const bool apply_reads = image;
    const std::string name = std::string(pause ? "pause" : "play") + ", setting " + (setting ? "on" : "off") + ", contact " + (contact ? "on" : "off") + ", occlusion " + (occlusion ? "on" : "off");
    Check(occlusion_reads == (occlusion && (setting || pause)) && contact_reads == contact && apply_reads == (contact || (occlusion && (setting || pause))),
          (name + ": the occlusion and bounce light, the contact shadows and the apply each read the right normal").c_str());
  }

  // the slots
  Check(ag::PackHigh(0x1234u, 0x2AAAu) == (0x2AAAu << 16 | 0x1234u) && ag::HighSlot(ag::PackHigh(7u, 32767u)) == 32767u && ag::LowHalf(ag::PackHigh(7u, 32767u)) == 7u, "a slot in the high half of a word round trips");
  Check(ag::HighSlot(ag::PackHigh(0xFFFFu, 0u)) == 0u, "no slot in the high half is slot 0, the heap's null texture: no image");
}

// ---------------------------------------------------------------------------
// the sources (given the src/gpu folder)
// ---------------------------------------------------------------------------
void SourceChecks(const std::string& gpu) {
  std::string cpp, header, common, main_ps, denoise, atrous, temporal, contact, apply, depth, normal, cmake, shaders_h, shader_blobs, gb_common, renderer;
  if (!Slurp(gpu + "/ao.cpp", &cpp) || !Slurp(gpu + "/ao.h", &header) || !Slurp(gpu + "/hlsl/ao_common.hlsli", &common) || !Slurp(gpu + "/hlsl/ao_main_ps.hlsl", &main_ps) ||
      !Slurp(gpu + "/hlsl/ao_denoise_ps.hlsl", &denoise) || !Slurp(gpu + "/hlsl/ao_atrous_ps.hlsl", &atrous) || !Slurp(gpu + "/hlsl/ao_temporal_ps.hlsl", &temporal) ||
      !Slurp(gpu + "/hlsl/ao_contact_ps.hlsl", &contact) || !Slurp(gpu + "/hlsl/ao_apply_ps.hlsl", &apply) || !Slurp(gpu + "/hlsl/ao_depth_ps.hlsl", &depth) ||
      !Slurp(gpu + "/hlsl/ao_normal_ps.hlsl", &normal) || !Slurp(gpu + "/CMakeLists.txt", &cmake) || !Slurp(gpu + "/host_shaders.h", &shaders_h) || !Slurp(gpu + "/host_shaders.cpp", &shader_blobs) ||
      !Slurp(gpu + "/hlsl/gbuffer_common.hlsli", &gb_common) || !Slurp(gpu + "/renderer.cpp", &renderer)) {
    Check(false, "the files of src/gpu could not be read (" + gpu + ")");
    return;
  }
  std::string gb_normal_hlsli, screen_extract_h;
  if (!Slurp(gpu + "/hlsl/ao_gbuffer_normal.hlsli", &gb_normal_hlsli) || !Slurp(gpu + "/screen_extract.h", &screen_extract_h)) {
    Check(false, "ao_gbuffer_normal.hlsli or screen_extract.h could not be read (" + gpu + ")");
    return;
  }
  // the setting: debug-only, live, on by default
  std::string gi;
  Check(Slurp(gpu + "/gi_integration.cpp", &gi) &&
            Has(gi, "have_camera_ = ao_->TriggerViewInverse(samples, pose);") &&
            Has(cpp, "return trigger_cameras_.ViewInverse(frame_, samples, out);"),
        "the probe field's pose read uses the main draw store independently of the AO resolve");
  const setting_source::Info setting = setting_source::Find(gpu, cpp, "mcla_gpu_ao_gbuffer_normals");
  Check(setting.found && !setting_source::DefaultIsTrue(setting), "the setting mcla_gpu_ao_gbuffer_normals exists and defaults to false (2026-11-20: the G-buffer stays off by default until a feature that needs it lands; its cost)");
  Check(setting.debug_only && setting.live, "... it is debug-only and live");
  const setting_source::Info agree = setting_source::Find(gpu, cpp, "mcla_gpu_ao_gbuffer_agree");
  Check(agree.found && agree.default_text == "0.85" && agree.debug_only && agree.live && agree.has_range && agree.range_lo == -1.0 && agree.range_hi == 1.0,
        "the setting mcla_gpu_ao_gbuffer_agree exists: debug-only, live, 0.85 by default (the rule's value, ao_gbuffer.h kAgreeCos), -1 to 1");
  Check(std::fabs(std::stod(agree.default_text) - double(ag::kAgreeCos)) < 1e-6, "... and its default is the header's cosine");
  Check(Has(cpp, "larecomp::settings::mcla_gpu_ao_gbuffer_normals.Get()"), "ao.cpp reads the setting");
  // the ask
  Check(Has(cpp, "gbuffer::Consumer::kAmbientOcclusion") && Has(cpp, "gbuffer::Consumer::kBounceLight") && Has(cpp, "ao_gbuffer::PlanesWanted(") && Has(cpp, "ao_gbuffer::BouncePlanesWanted(") &&
            Has(cpp, "surface_planes |= ao_gbuffer::CharacterMarkPlanes(contact, larecomp::settings::mcla_gpu_car_shadow_map.Get() != \"off\", rt_ao_ && rt_ao_->wanted());"),
        "ao.cpp asks the G-buffer for the normal plane through GBuffer::Want, for the occlusion and the bounce light");
  Check(Has(cpp, "ao_gbuffer::Decide(") && Has(cpp, "ao_gbuffer::ChooseCamera(") && Has(cpp, "ao_gbuffer::RowsFromViewInverse(") && Has(cpp, "ao_gbuffer::RotationDifference("), "ao.cpp decides the frame with the header's rules");
  Check(Has(renderer, "ao_.SetGBuffer(&gbuffer_)"), "renderer.cpp gives the occlusion the G-buffer");
  Check(Has(cpp, "frame.Has(gbuffer::kPlaneMaterial) && frame.CoversPicture(plan.render[0], plan.render[1])"),
        "bounce apply accepts a material plane covering the picture");
  Check(Has(apply, "const int2 pixel = int2(position.xy);") && Has(apply, "GiLoadMaterial(pixel, material_code - 1u)"),
        "bounce material uses picture pixel coordinates");
  std::string vpl, vpl_shader, composite;
  Check(Slurp(gpu + "/vpl.cpp", &vpl) && Slurp(gpu + "/hlsl/vpl.hlsl", &vpl_shader) &&
            Slurp(gpu + "/hlsl/light_composite.hlsl", &composite), "read virtual-light sources");
  Check(Has(vpl, "gb.CoversPicture(sf.render[0], sf.render[1]) && gb.host_samples == samples"),
        "virtual lights accept covering planes with matching samples");
  Check(Has(vpl_shader, "clamp(base + int2(i, j), int2(0, 0), int2(v.sizes.xy) - 1)") &&
            Has(vpl_shader, "Plane(v, v.guides.x, pixel)") &&
            Has(composite, "all(int2(position.xy) < int2(v.sizes.xy))"),
        "virtual-light picture reads avoid padding");

  // the shared include: every consumer asks AoNormalAt, nobody else reconstructs
  Check(Has(common, "float3 AoNormalAt(") && Has(common, "#include \"gbuffer_common.hlsli\"") && Has(common, "float3 AoNormalFromImage("), "ao_common.hlsli: AoNormalAt picks the image or the depth, the old reconstruction stays");
  size_t calls = 0;
  for (const std::string* text : {&main_ps, &denoise, &atrous, &temporal, &contact}) calls += Count(*text, "AoNormalFromImage(");
  Check(calls == 0, Num("no consumer pass calls AoNormalFromImage directly any more (%.0f left)", double(calls)));
  Check(Count(main_ps, "AoNormalAt(") == 2 && Count(denoise, "AoNormalAt(") == 2 && Count(atrous, "AoNormalAt(") == 1 && Count(temporal, "AoNormalAt(") == 2 && Count(contact, "AoNormalAt(") == 2,
        "the main pass (plain and bounce), the denoise (plain and bounce), the a-trous, the accumulation (plain and bounce) and the contact march (twice) read AoNormalAt");
  // the fields the passes read the slot from, as ao.h and the header say
  Check(Has(main_ps, "uint(g_push.lin.y)"), "the main pass reads the normal slot from lin.y (a number, as the traced image's slot in lin.x)");
  Check(Has(denoise, "g_push.slots2.w") && Has(atrous, "g_push.slots2.w"), "the denoise and the a-trous read the normal slot from slots2.w");
  Check(Has(temporal, "g_push.slots.y >> 16") && Has(temporal, "g_push.slots.y & 0xFFu"), "the accumulation reads it from the high half of slots.y, the host sample from its low byte");
  Check(Has(contact, "g_push.slots.y >> 16"), "the contact march reads it from the high half of slots.y");
  // The wiring of that rule: the contact's image must not reach the occlusion's or the bounce light's passes.
  Check(Has(cpp, "const bool occlusion_normals = ao_gbuffer::OcclusionNormals(larecomp::settings::mcla_gpu_ao_gbuffer_normals.Get(), facts.pause_fx);") &&
            Has(cpp, "out->occlusion = occlusion_normals;") && Has(cpp, "normals_.ao_slot = normals_.occlusion ? NormalImage().slot : 0u;"),
        "the occlusion's and bounce light's image slot is empty unless their normals are asked for");
  Check(Has(cpp, "rtao_in.normal_slot = normals_.occlusion ? normals_.ao_slot : kNoSlot;") && Has(cpp, "adopted.normal = normals_.occlusion;") &&
            Has(cpp, "if (!normals_.occlusion) {\n    if (gi_normal_.texture) {"),
        "the ray traced occlusion, the published product and the quarter bounce light follow the same rule");
  Check(Has(cpp, "if (normals_.on && !normals_.occlusion) push.slots[3] |= ao_gbuffer::kApplyBounceDepthNormalFlag;") &&
            Has(apply, "QuarterGiAt(pixel, tc, pc, bounce_normal,") && Has(apply, "saturate(dot(bounce_normal, pc"),
        "the bounce light in the apply takes the depth's normal where only the contact shadows take the plane's");
  Check(Has(apply, "g_push.slots.w >> 16") && Has(apply, "g_push.slots.w & 0x7FFFu") && Has(apply, "g_push.slots.w & 0x8000u"), "the apply reads it from the high half of slots.w, the depth's slot and the bounce flag from the low half");
  Check(Count(apply, "g_push.slots.w") == Count(apply, "g_push.slots.w >> 16") + Count(apply, "g_push.slots.w & 0x7FFFu") + Count(apply, "g_push.slots.w & 0x8000u"), "the apply never reads the whole of slots.w any more");
  // the facing of the bounce light
  Check(Has(main_ps, "AoGbFacingFromNormal("), "the bounce light's facing test reads the sample's normal");
  // The depth pass uses the chosen sample's vehicle ID and packs its index when slots2.w is set.
  Check(Has(depth, "const uint id = DepthVehicleId(source);\n  float marked = AoSetVehicleBit(t, id != 0u);") &&
            Has(depth, "marked = g_push.slots2.w != 0u ? AoGbSetSource(marked, source_index) : marked;"),
        "the depth pass keeps the vehicle mark and writes the source index when asked");
  // the new pass and its registration
  Check(Has(normal, "AoNormalFromImage(") && Has(normal, "AoGbSourceOf("), "ao_normal_ps.hlsl: reads RT1 and the depth's normal at the depth's source texel");
  // the whole of the choice is the .hlsli's function, which the host test runs; the pass calls it with the sky flag, the edge, the texel, the pixel's position, the camera's rows, the depth's normal and the push block's cosine,
  // and makes no part of the choice itself
  Check(Has(normal, "const bool sky = tc >= kAoSky * 0.5f;") &&
            Has(normal, "AoGbChooseNormal(sky, AoGbOnBorder(pixel.x, pixel.y, isize.x, isize.y), rt1, pc, g_push.lin.xyz, g_push.shape.xyz, g_push.light.xyz, depth_normal, g_push.lens.z, skin)") &&
            Has(normal, "rt1 = LoadRt1(source);") && Has(normal, "depth_normal = AoNormalFromImage(depth_slot, pixel, isize, tc, pc);"),
        "ao_normal_ps.hlsl: gives the choice to AoGbChooseNormal (the function the host test runs) with its sky flag, its edge, its texel, its depth normal and the push block's cosine");
  Check(Count(normal, "AoGbAgrees(") == 0 && Count(normal, "AoGbViewNormal(") == 0 && Count(normal, "return float4(GbOctEncode(float3(") == 0 && Count(normal, "normal = picked") == 0,
        "ao_normal_ps.hlsl: no part of the choice (the agreement, the plane's pick, the sky's normal) is made in the pass itself");
  Check(Has(gb_normal_hlsli, "const float share = border ? 1.0f : AoGbPlaneWeight(dot(plane_normal, depth_normal), agree_cos, skin);"),
        "ao_gbuffer_normal.hlsli: AoGbChooseNormal asks the agreement of every plane normal inside the image");
  Check(Has(screen_extract_h, "push.lens[2] = n.agree_cos;") && Has(cpp, "push.lens[2] = normals.agree_cos;") && Has(cpp, "out->agree_cos = float(std::clamp(larecomp::settings::mcla_gpu_ao_gbuffer_agree.Get(), -1.0, 1.0));"),
        "the cosine reaches the pass in lens.z from both recorders, from the diagnostic setting");
  Check(Has(cmake, "larecomp_gpu_host_shader(ao_normal_ps ps_6_0 DEFINES AO_NORMAL_MS=0)") && Has(cmake, "larecomp_gpu_host_shader(ao_normal_ms_ps ps_6_0 SOURCE ao_normal_ps DEFINES AO_NORMAL_MS=1)"),
        "CMakeLists.txt builds the normal pass for one sample and for the host's MSAA level");
  Check(Has(cmake, "add_executable(larecomp_ao_gbuffer_test EXCLUDE_FROM_ALL ao_gbuffer_test.cpp)"), "CMakeLists.txt has this test's target");
  Check(Has(shaders_h, "MCLA_GPU_HOST_SHADER_BLOB(ao_normal_ps)") && Has(shaders_h, "MCLA_GPU_HOST_SHADER_BLOB(ao_normal_ms_ps)") && Has(shader_blobs, "ao_normal_ps.hlsl.dxil.h") &&
            Has(shader_blobs, "ao_normal_ps.hlsl.spirv.h") && Has(shader_blobs, "ao_normal_ms_ps.hlsl.dxil.h") && Has(shader_blobs, "ao_normal_ms_ps.hlsl.spirv.h"),
        "host_shaders.h includes and returns both blobs");
  // the flag of the depth pass and the frame's images
  Check(Has(cpp, "kPassNormal") && Has(cpp, "kVNormal") && Has(cpp, "kVNormalMs") && Has(header, "kPassNormalMs"), "ao.cpp / ao.h have the normal pass and its two variants");
  // the render path writes the sky as a direction too: no code of the prepass needs the no-data code
  Check(Has(gb_common, "float3 GbRt1Decode(float2 rt1)") && Has(gb_common, "bool GbRt1Valid(float2 rt1)"), "gbuffer_common.hlsli still has the decode and the validity test");
}

}  // namespace

int main(int argc, char** argv) {
  std::string gpu;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--print") {
      g_print = true;
    } else {
      gpu = arg;
    }
  }
  // The guest pads render targets; the old exact-size gate rejected these frames.
  gb::GBufferFrame frame;
  frame.valid = gb::PlaneBit(gb::kPlaneMaterial);
  frame.slot[gb::kPlaneMaterial] = 3;
  frame.width = 1920;
  frame.height = 1104;
  Check(frame.CoversPicture(1920, 1080), "padded height covers the picture");
  frame.height = 1088;
  Check(frame.CoversPicture(1920, 1080), "1088-line target covers 1080 lines");
  frame.height = 1080;
  Check(frame.CoversPicture(1920, 1080), "an exact target covers the picture");
  frame.width = 1280;
  frame.height = 736;
  Check(frame.CoversPicture(1280, 720), "736-line target covers 720 lines");
  Check(!frame.CoversPicture(1281, 720) && !frame.CoversPicture(1280, 737),
        "a target short in either dimension does not cover the picture");
  RowChecks();
  PlaneChecks();
  PickChecks();
  PaneChecks();
  ChooseChecks();
  DepthBitChecks();
  FacingChecks();
  ShaderChecks();
  RuleChecks();
  if (!gpu.empty()) {
    SourceChecks(gpu);
  } else {
    std::printf("(no src/gpu folder given: the source checks were left out)\n");
  }
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
