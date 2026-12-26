// Check of the paused car's motion blur (paused_blur.h). A program of its own: no renderer, no ReXGlue, no GPU; it exits
// 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_paused_blur_test     (src/gpu/CMakeLists.txt)
//
// The compile by hand: clang++ -std=c++23 paused_blur_test.cpp paused_blur.cpp cut_request.cpp -I.. -o paused_blur_test.exe

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "cut_request.h"
#include "paused_blur.h"

using namespace mcla::gpu;
using paused_blur::PausedBlur;
using temporal::Mat4;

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

void Near(double got, double want, const std::string& what, double tol = 0.05) {
  ++g_checks;
  if (!(std::fabs(got - want) <= tol)) {
    ++g_failed;
    std::printf("FAILED: %s: got %.6g, want %.6g\n", what.c_str(), got, want);
  }
}

// A level camera at the origin, looking along -z (yaw 0) or turned about y; 1280x720, a 90 degree lens. Every vehicle
// slot and the world's hold this frame's own matrix, as NeutralizeMotionBlur makes them.
std::vector<float> Bank(double yaw_deg = 0.0) {
  const double a = yaw_deg * 3.14159265358979323846 / 180.0;
  const double right[3] = {std::cos(a), 0.0, -std::sin(a)};
  const double back[3] = {std::sin(a), 0.0, std::cos(a)};
  std::vector<float> bank(256 * 4, 0.0f);
  // view-projection: clip x = dot(p, right), y = p.y, w = dot(p, -back), z = w - 1
  for (int r = 0; r < 3; ++r) {
    bank[(8 + r) * 4 + 0] = float(right[r]);
    bank[(8 + r) * 4 + 1] = r == 1 ? 1.0f : 0.0f;
    bank[(8 + r) * 4 + 2] = float(-back[r]);
    bank[(8 + r) * 4 + 3] = float(-back[r]);
  }
  bank[11 * 4 + 2] = -1.0f;
  for (int c = 0; c < 3; ++c) {
    bank[12 * 4 + c] = float(right[c]);
    bank[14 * 4 + c] = float(back[c]);
  }
  bank[62 * 4 + 0] = 1280.0f;
  bank[62 * 4 + 1] = 720.0f;
  cut::NeutralizeMotionBlur(bank.data());
  return bank;
}

// The streak of a world point under slot k: how far the slot puts it from where this frame has it, in pixels (x, y).
void Streak(const std::vector<float>& bank, uint32_t k, const double p[3], double out[2]) {
  double now[4] = {};
  double before[4] = {};
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      const double v = r < 3 ? p[r] : 1.0;
      now[c] += v * bank[(8 + r) * 4 + c];
      before[c] += v * bank[(cut::kBlurFirstRegister + 4 * k + r) * 4 + c];
    }
  }
  out[0] = before[0] / before[3] - 640.0 * (now[0] / now[3] + 1.0);
  out[1] = before[1] / before[3] - 360.0 * (1.0 - now[1] / now[3]);
}

double Length(const std::vector<float>& bank, uint32_t k, const double p[3]) {
  double s[2];
  Streak(bank, k, p, s);
  return std::hypot(s[0], s[1]);
}

// A car part that drove `dx` metres along x since the frame before.
Mat4 Drive(double dx) {
  Mat4 m = temporal::Identity();
  m.m[3][0] = -dx;
  return m;
}

// A turn of `deg` about the z axis through `c`, together with a drive: a rolling wheel.
Mat4 Wheel(const double c[3], double deg, double dx) {
  const double a = deg * 3.14159265358979323846 / 180.0;
  Mat4 m = temporal::Identity();
  m.m[0][0] = std::cos(a);
  m.m[0][1] = std::sin(a);
  m.m[1][0] = -std::sin(a);
  m.m[1][1] = std::cos(a);
  m.m[3][0] = c[0] - (c[0] * m.m[0][0] + c[1] * m.m[1][0]) - dx;
  m.m[3][1] = c[1] - (c[0] * m.m[0][1] + c[1] * m.m[1][1]);
  return m;
}

constexpr double kBody[3] = {0.0, 0.0, -10.0};
constexpr double kOther[3] = {4.0, 0.0, -12.0};

// A frame's draws: part id at each place (three draws each, one of them far off: the middle does not follow it).
void Draws(PausedBlur& b, const std::vector<std::pair<uint32_t, const double*>>& parts) {
  b.EndFrame();
  for (const auto& [id, at] : parts) {
    b.NoteDraw(1u | (1u << id), at);
    b.NoteDraw(1u << id, at);
    const double stray[3] = {at[0] + 15.0, at[1], at[2] - 9.0};
    b.NoteDraw(1u << id, stray);
  }
}

// One frame of play: the body (id 1) drives `dx`, the other car (id 2) stands.
void Play(PausedBlur& b, double dx, double step, const double* body = kBody) {
  Draws(b, {{1, body}, {2, kOther}});
  Mat4 motion[paused_blur::kIds] = {};
  motion[1] = Drive(dx);
  motion[2] = temporal::Identity();
  b.Play(0b110, motion, step);
}

// The last frame before the menu flag: the game's matrices there are already the paused ones (one common motion, and a
// slot with something else).
void Last(PausedBlur& b) {
  const double third[3] = {-6.0, 0.0, -14.0};
  Draws(b, {{1, kBody}, {2, kOther}, {3, third}});
  Mat4 motion[paused_blur::kIds] = {};
  motion[1] = motion[2] = Drive(0.7);
  motion[3] = Wheel(third, 170.0, 9.0);
  b.Play(0b1110, motion, 1.0 / 30.0);
}

void TestStreakIsKept() {
  PausedBlur b;
  Play(b, 0.5, 1.0 / 30.0);
  Last(b);
  Draws(b, {{1, kBody}, {2, kOther}});
  std::vector<float> first = Bank();
  Check(b.Paused(first.data()) == 2, "both parts are found again");
  // 0.5 m at 10 m ahead, 90 degree lens: 640 * 0.05 = 32 pixels, against the drive.
  double s[2];
  Streak(first, 1, kBody, s);
  Near(s[0], -32.0, "the moving car keeps the streak of the frame before the last, not the paused matrices'");
  Near(s[1], 0.0, "... along its movement");
  Near(Length(first, 2, kOther), 0.0, "a parked car: none");
  Near(Length(first, 0, kBody), 0.0, "the world's slot is not touched");
  Near(Length(first, 3, kBody), 0.0, "a slot without a part is not touched");
  bool same = true;
  for (int frame = 0; frame < 100; ++frame) {
    Draws(b, {{1, kBody}, {2, kOther}});
    std::vector<float> bank = Bank();
    b.Paused(bank.data());
    same = same && std::memcmp(bank.data(), first.data(), bank.size() * sizeof(float)) == 0;
  }
  Check(same, "the same constants over 100 paused frames");

  // the IDs are handed out again in another order
  Draws(b, {{5, kBody}, {1, kOther}});
  std::vector<float> swapped = Bank();
  b.Paused(swapped.data());
  Streak(swapped, 5, kBody, s);
  Near(s[0], -32.0, "a part keeps its streak under another ID");
  Near(Length(swapped, 1, kOther), 0.0, "... and the parked car stays still under the moving one's old ID");

  // the photo camera turns: the same movement in the world, seen from the new camera
  Draws(b, {{1, kBody}, {2, kOther}});
  std::vector<float> turned = Bank(30.0);
  b.Paused(turned.data());
  std::vector<float> want = Bank(30.0);
  const Mat4 moved = Drive(0.5);
  Mat4 slot;
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) slot.m[r][c] = want[(cut::kBlurFirstRegister + 4 + r) * 4 + c];
  }
  const Mat4 product = temporal::Mul(moved, slot);
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) want[(cut::kBlurFirstRegister + 4 + r) * 4 + c] = float(product.m[r][c]);
  }
  double got[2];
  double expected[2];
  Streak(turned, 1, kBody, got);
  Streak(want, 1, kBody, expected);
  Near(got[0], expected[0], "after a turn of the camera: the streak of the movement in the world (x)");
  Near(got[1], expected[1], "... (y)");
  Check(std::fabs(got[0]) > 10.0, "... and it is a streak");

  // a part that was not there before the pause, far from any kept one
  const double elsewhere[3] = {-20.0, 0.0, -30.0};
  Draws(b, {{1, elsewhere}});
  std::vector<float> unknown = Bank();
  Check(b.Paused(unknown.data()) == 0, "an unknown part takes no motion");
}

void TestShutter() {
  PausedBlur b;
  Play(b, 0.5 * 30.0 / 144.0, 1.0 / 144.0);  // the same speed at 144 fps
  Last(b);
  Draws(b, {{1, kBody}});
  std::vector<float> bank = Bank();
  b.Paused(bank.data());
  double s[2];
  Streak(bank, 1, kBody, s);
  Near(s[0], -32.0, "at 144 fps the streak is a 30 fps frame's", 0.1);

  Play(b, 1.0, 1.0 / 15.0);  // and at 15 fps
  Last(b);
  Draws(b, {{1, kBody}});
  bank = Bank();
  b.Paused(bank.data());
  Streak(bank, 1, kBody, s);
  Near(s[0], -32.0, "... and at 15 fps");
}

// At speed the last kept frame is one frame behind the paused pose, and the car is found where it went.
void TestFastCar() {
  PausedBlur b;
  const double before[3] = {-1.5, 0.0, -10.0};
  Play(b, 1.5, 1.0 / 30.0, before);
  Last(b);  // the body now stands at kBody, 1.5 m on
  Draws(b, {{1, kBody}, {2, kOther}});
  std::vector<float> bank = Bank();
  Check(b.Paused(bank.data()) == 2, "a fast car is found where it went");
  double s[2];
  Streak(bank, 1, kBody, s);
  Near(s[0], -96.0, "... with its streak", 0.2);
}

// A wheel's turn is about the wheel where it stands when paused, not where the motion was read.
void TestWheel() {
  PausedBlur b;
  const double before[3] = {-0.5, 0.0, -10.0};
  Draws(b, {{1, before}, {2, kOther}});
  Mat4 motion[paused_blur::kIds] = {};
  motion[1] = Wheel(before, 20.0, 0.5);
  motion[2] = temporal::Identity();
  b.Play(0b110, motion, 1.0 / 30.0);
  Last(b);
  Draws(b, {{1, kBody}, {2, kOther}});
  std::vector<float> bank = Bank();
  b.Paused(bank.data());
  Near(Length(bank, 1, kBody), 32.0, "a wheel's hub streaks by its travel alone", 0.2);
}

void TestOrder() {
  PausedBlur b;
  Draws(b, {{1, kBody}});
  std::vector<float> bank = Bank();
  Check(b.Paused(bank.data()) == 0, "paused before any frame of play: nothing");

  // one frame of play is not enough: it may be the one with the paused matrices
  Play(b, 0.5, 1.0 / 30.0);
  Draws(b, {{1, kBody}});
  bank = Bank();
  Check(b.Paused(bank.data()) == 0, "a single frame of play: nothing");

  Play(b, 0.0, 1.0 / 30.0);
  Last(b);
  Draws(b, {{1, kBody}, {2, kOther}});
  bank = Bank();
  b.Paused(bank.data());
  Near(Length(bank, 1, kBody), 0.0, "a car that stopped before the pause stays sharp");

  // a frame with no game time (nothing ran) is not a frame of play
  Play(b, 0.5, 1.0 / 30.0);
  Last(b);
  Play(b, 0.0, 0.0);
  Draws(b, {{1, kBody}});
  bank = Bank();
  b.Paused(bank.data());
  Near(Length(bank, 1, kBody), 32.0, "a frame without game time changes nothing");

  // play goes on: the next pause takes the new motion
  Play(b, 0.25, 1.0 / 30.0);
  Last(b);
  Draws(b, {{1, kBody}});
  bank = Bank();
  b.Paused(bank.data());
  Near(Length(bank, 1, kBody), 16.0, "a later pause takes the later motion");
}

// One frame of play between two menus (pause menu to photo mode): that frame holds the paused matrices.
void TestOneFrameBetweenMenus() {
  PausedBlur b;
  Play(b, 0.5, 1.0 / 30.0);
  Last(b);
  Draws(b, {{1, kBody}, {2, kOther}});
  std::vector<float> bank = Bank();
  b.Paused(bank.data());
  Last(b);
  Draws(b, {{1, kBody}, {2, kOther}});
  bank = Bank();
  b.Paused(bank.data());
  Near(Length(bank, 1, kBody), 32.0, "one frame of play between two menus: the first pause's streak, not that frame's");

  PausedBlur fresh;
  Last(fresh);
  Draws(fresh, {{1, kBody}});
  bank = Bank();
  fresh.Paused(bank.data());
  Last(fresh);
  Draws(fresh, {{1, kBody}});
  bank = Bank();
  Check(fresh.Paused(bank.data()) == 0, "... and with nothing kept before, none");
}

// A respawn or a teleport in the frame read is no streak; the fastest car's frame is.
void TestTeleport() {
  PausedBlur b;
  Play(b, 26.0, 1.0 / 30.0);
  Last(b);
  Draws(b, {{1, kBody}, {2, kOther}});
  std::vector<float> bank = Bank();
  Check(b.Paused(bank.data()) == 1, "a part that jumped 26 m in a frame takes no motion, the others keep theirs");
  Near(Length(bank, 1, kBody), 0.0, "... and it stays sharp");

  const double before[3] = {-3.3, 0.0, -10.0};
  Play(b, 3.3, 1.0 / 30.0, before);  // 99 m/s
  Last(b);
  Draws(b, {{1, kBody}, {2, kOther}});
  bank = Bank();
  Check(b.Paused(bank.data()) == 2, "357 km/h is a car");

  Play(b, 1.0, 1.0 / 240.0);  // 1 m in a 240 fps frame: 240 m/s
  Last(b);
  Draws(b, {{1, kBody}, {2, kOther}});
  bank = Bank();
  Check(b.Paused(bank.data()) == 1, "the limit is a speed: a short frame allows less distance");
}

// Driving costs the render thread no part middles, and a pause works them out for two frames once.
void TestCost() {
  PausedBlur b;
  double places[paused_blur::kIds][3] = {};
  Mat4 motion[paused_blur::kIds] = {};
  for (uint32_t k = 1; k < paused_blur::kIds; ++k) {
    places[k][0] = 3.0 * k;
    places[k][2] = -20.0;
    motion[k] = Drive(0.5);
  }
  std::chrono::nanoseconds in_play{0};
  constexpr int kFrames = 100;
  for (int frame = 0; frame < kFrames; ++frame) {
    b.EndFrame();
    for (size_t draw = 0; draw < paused_blur::kMaxDraws; ++draw) {
      for (uint32_t k = 1; k < paused_blur::kIds; ++k) b.NoteDraw(1u << k, places[k]);
    }
    const auto start = std::chrono::steady_clock::now();
    b.Play(0xfffffe, motion, 1.0 / 60.0);
    in_play += std::chrono::steady_clock::now() - start;
  }
  Check(b.middles() == 0, "100 frames of play work out no part middles");
  std::printf("Play with 23 parts of %zu draws each: %lld ns a frame\n", paused_blur::kMaxDraws,
              static_cast<long long>(in_play.count() / kFrames));

  std::vector<float> bank = Bank();
  b.EndFrame();
  for (uint32_t k = 1; k < paused_blur::kIds; ++k) b.NoteDraw(1u << k, places[k]);
  Check(b.Paused(bank.data()) == 23, "23 parts found");
  Check(b.middles() == 69, "the first paused frame: 23 middles for each of two kept frames and 23 for its own");
  b.Paused(bank.data());
  Check(b.middles() == 92, "a later paused frame: its own 23");
}

void TestOption() {
  PausedBlur b;
  Play(b, 0.5, 1.0 / 30.0);
  Last(b);
  Draws(b, {{1, kBody}});
  std::vector<float> bank = Bank();
  Check(b.Paused(bank.data()) == 1, "a pause keeps the streak");
  b.Forget();
  Draws(b, {{1, kBody}});
  bank = Bank();
  Check(b.Paused(bank.data()) == 0, "switched off during play: nothing is left over");

  Check(paused_blur::Keeps(true, false), "MOTION BLUR on: the streak is kept");
  Check(!paused_blur::Keeps(true, true), "MOTION BLUR off: none");
  Check(!paused_blur::Keeps(false, false), "the comparison switch off: none");
}

}  // namespace

int main() {
  TestStreakIsKept();
  TestShutter();
  TestFastCar();
  TestWheel();
  TestOrder();
  TestOneFrameBetweenMenus();
  TestTeleport();
  TestCost();
  TestOption();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
