// Where the clouds' history is read from (clouds_motion_rules.h and the arithmetic of
// hlsl/clouds_resolve_cs.hlsl): a cloud at a known distance under a still camera, a turn, a drive
// forward and a drive sideways has to be found where the previous camera saw it.
//
// Build the CMake target larecomp_clouds_motion_rules_test and run it (exit 0 = passed).

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "clouds_motion_rules.h"

using mcla::gpu::temporal::Mat4;
namespace clouds = mcla::gpu::clouds;

namespace {
int failures = 0;
void Check(bool ok, const char* what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what);
  }
}

constexpr double kTanX = 0.52491, kTanY = 0.29526;
constexpr double kWidth = 640, kHeight = 360;  // the march of a 1280x720 picture

// A level camera at `pos` turned `yaw` radians from -z toward +x.
struct Camera {
  double pos[3];
  double yaw;
  double right(int i) const { return i == 0 ? std::cos(yaw) : i == 2 ? std::sin(yaw) : 0.0; }
  double forward(int i) const { return i == 0 ? std::sin(yaw) : i == 2 ? -std::cos(yaw) : 0.0; }
  static double up(int i) { return i == 1 ? 1.0 : 0.0; }

  Mat4 ViewProjection() const {
    Mat4 m{};
    for (int i = 0; i < 3; ++i) {
      m.m[i][0] = right(i) / kTanX;
      m.m[i][1] = up(i) / kTanY;
      m.m[i][3] = forward(i);
    }
    for (int c = 0; c < 4; ++c) {
      m.m[3][c] = -(pos[0] * m.m[0][c] + pos[1] * m.m[1][c] + pos[2] * m.m[2][c]);
    }
    return m;
  }
};

// The world direction of the texel (x, y) of `camera` (CloudRayFromUV).
void Ray(const Camera& camera, double x, double y, double out[3]) {
  const double nx = (x + 0.5) / kWidth * 2 - 1, ny = 1 - (y + 0.5) / kHeight * 2;
  double length = 0;
  for (int i = 0; i < 3; ++i) {
    out[i] = camera.forward(i) + camera.right(i) * nx * kTanX + camera.up(i) * ny * kTanY;
    length += out[i] * out[i];
  }
  for (int i = 0; i < 3; ++i) out[i] /= std::sqrt(length);
}

// The texel the shader reads the history at for a cloud `distance` metres along the ray of the
// texel (x, y) of `now`, given the matrix of `before` (ReprojectPrevUV).
bool History(const Camera& now, const Camera& before, double x, double y, double distance,
             double* hx, double* hy) {
  float vp[4][4];
  clouds::CameraRelativePrevVp(before.ViewProjection(), now.pos, vp);
  double ray[3];
  Ray(now, x, y, ray);
  float clip[4];
  for (int c = 0; c < 4; ++c) {
    clip[c] = vp[3][c];
    for (int i = 0; i < 3; ++i) clip[c] += float(ray[i] * distance) * vp[i][c];
  }
  if (clip[3] <= 1e-4f) return false;
  *hx = (clip[0] / clip[3] * 0.5 + 0.5) * kWidth - 0.5;
  *hy = (0.5 - clip[1] / clip[3] * 0.5) * kHeight - 0.5;
  return true;
}

// Where the previous camera saw the same world point, worked out without the matrices.
void Seen(const Camera& now, const Camera& before, double x, double y, double distance, double* sx,
          double* sy) {
  double ray[3];
  Ray(now, x, y, ray);
  double vx = 0, vy = 0, vz = 0;
  for (int i = 0; i < 3; ++i) {
    const double rel = now.pos[i] + ray[i] * distance - before.pos[i];
    vx += rel * before.right(i);
    vy += rel * before.up(i);
    vz += rel * before.forward(i);
  }
  *sx = (vx / vz / kTanX * 0.5 + 0.5) * kWidth - 0.5;
  *sy = (0.5 - vy / vz / kTanY * 0.5) * kHeight - 0.5;
}

void Case(const char* name, const Camera& now, const Camera& before, double distance,
          double moved_texels) {
  for (double x : {200.0, 320.0, 440.0}) {
    for (double y : {90.0, 180.0}) {
      double hx = 0, hy = 0, sx = 0, sy = 0;
      Seen(now, before, x, y, distance, &sx, &sy);
      Check(History(now, before, x, y, distance, &hx, &hy) && std::fabs(hx - sx) < 0.05 &&
                std::fabs(hy - sy) < 0.05,
            name);
    }
  }
  double hx = 0, hy = 0;
  History(now, before, 319.5, 179.5, distance, &hx, &hy);
  const double moved = std::hypot(hx - 319.5, hy - 179.5);
  std::printf("%s: the middle texel's history is %.2f texels away\n", name, moved);
  Check(std::fabs(moved - moved_texels) < 0.02 * moved_texels + 0.05, name);
}
}  // namespace

int main(int argc, char** argv) {
  const Camera base{{864.9, 39.8, -1415.1}, 1.0};
  const double focal = kWidth / 2 / kTanX;  // texels
  Case("still", base, base, 1500, 0.0);
  // 100 degrees a second at 30 frames a second.
  const double turn = 100.0 / 30.0 * 3.14159265358979 / 180.0;
  Camera turned = base;
  turned.yaw += turn;
  Case("turn", turned, base, 1500, focal * std::tan(turn));
  // 60 m/s: 2 m a frame. Straight ahead the middle does not move; sideways it moves 2 m in 1500.
  Camera ahead = base, aside = base;
  for (int i = 0; i < 3; ++i) {
    ahead.pos[i] += base.forward(i) * 2.0;
    aside.pos[i] += base.right(i) * 2.0;
  }
  Case("forward", ahead, base, 1500, 0.0);
  Case("sideways", aside, base, 1500, focal * 2.0 / 1500);

  uint64_t recorded = 0;
  Check(clouds::FirstCopyOfFrame(recorded, 1), "a frame's first copy records");
  Check(!clouds::FirstCopyOfFrame(recorded, 1), "the second tile's copy does not");
  Check(!clouds::FirstCopyOfFrame(recorded, 1), "nor a third");
  Check(clouds::FirstCopyOfFrame(recorded, 2), "the next frame records again");

  // The call only the game can run: the text of the renderer's source has to hold it.
  const std::filesystem::path gpu =
      argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path(__FILE__).parent_path();
  std::ifstream in(gpu / "clouds.cpp", std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  Check(text.str().find("if (!clouds::FirstCopyOfFrame(recorded_frame_, frame_))") !=
            std::string::npos,
        "the clouds are recorded once a frame");

  std::printf(failures ? "%d failures\n" : "passed\n", failures);
  return failures ? 1 : 0;
}
