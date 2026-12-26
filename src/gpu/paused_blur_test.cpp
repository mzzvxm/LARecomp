// Check of the paused car's motion blur (paused_blur.h). A program of its own: no renderer, no ReXGlue, no GPU; it exits
// 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_paused_blur_test     (src/gpu/CMakeLists.txt)
//
// The compile by hand: clang++ -std=c++23 paused_blur_test.cpp paused_blur.cpp cut_request.cpp -I.. -o paused_blur_test.exe

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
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

const Mat4 kStill = temporal::Identity();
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
  b.Play(0b110, motion, &kStill, step);
}

// The last frame before the menu flag: the game's matrices there are already the paused ones (one common motion, and a
// slot with something else).
void Last(PausedBlur& b) {
  const double third[3] = {-6.0, 0.0, -14.0};
  Draws(b, {{1, kBody}, {2, kOther}, {3, third}});
  Mat4 motion[paused_blur::kIds] = {};
  motion[1] = motion[2] = Drive(0.7);
  motion[3] = Wheel(third, 170.0, 9.0);
  b.Play(0b1110, motion, &kStill, 1.0 / 30.0);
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
  b.Play(0b110, motion, &kStill, 1.0 / 30.0);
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

// ---------------------------------------------------------------------------------------------- the camera moves too

struct Pose {
  double yaw = 0.0;
  double at[3] = {};
};

// Bank() for a camera that stands somewhere else.
std::vector<float> BankAt(const Pose& pose) {
  std::vector<float> bank = Bank(pose.yaw);
  for (int c = 0; c < 4; ++c) {
    double v = 0.0;
    for (int r = 0; r < 3; ++r) v -= pose.at[r] * double(bank[(8 + r) * 4 + c]);
    bank[11 * 4 + c] = float(v + (c == 2 ? -1.0 : 0.0));
  }
  for (int c = 0; c < 3; ++c) bank[15 * 4 + c] = float(pose.at[c]);
  cut::NeutralizeMotionBlur(bank.data());
  return bank;
}

Mat4 Slot(const std::vector<float>& bank, uint32_t k) {
  Mat4 m;
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) m.m[r][c] = bank[(cut::kBlurFirstRegister + 4 * k + r) * 4 + c];
  }
  return m;
}

void SetSlot(std::vector<float>& bank, uint32_t k, const Mat4& m) {
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) bank[(cut::kBlurFirstRegister + 4 * k + r) * 4 + c] = float(m.m[r][c]);
  }
}

// The blur draw of a frame of play as the game makes it: c69 is the previous camera's, each part's slot its own motion and
// then that.
std::vector<float> PlayBank(const Pose& now, const Pose& before, const std::vector<std::pair<uint32_t, Mat4>>& parts) {
  std::vector<float> bank = BankAt(now);
  const Mat4 previous = Slot(BankAt(before), 0);
  SetSlot(bank, 0, previous);
  for (const auto& [id, motion] : parts) SetSlot(bank, id, temporal::Mul(motion, previous));
  return bank;
}

struct Car {
  double at[3];       // where it stands in the frame read
  double velocity;    // along x, m/s
};

// A frame of play with a camera driving along x at `camera` m/s, the cars at their speeds; then the frame before the menu
// flag. Fills `play` with what play drew for the frame read.
void Driving(PausedBlur& b, double camera, double fps, const std::vector<Car>& cars, std::vector<float>* play,
             double turn = 0.0) {
  const double step = 1.0 / fps;
  const Pose now;
  Pose before;
  before.yaw = -turn;
  before.at[0] = -camera * step;
  std::vector<std::pair<uint32_t, const double*>> draws;
  std::vector<std::pair<uint32_t, Mat4>> parts;
  Mat4 motion[paused_blur::kIds] = {};
  uint32_t valid = 0;
  for (size_t i = 0; i < cars.size(); ++i) {
    const uint32_t id = uint32_t(i + 1);
    draws.push_back({id, cars[i].at});
    motion[id] = Drive(cars[i].velocity * step);
    parts.push_back({id, motion[id]});
    valid |= 1u << id;
  }
  *play = PlayBank(now, before, parts);
  Draws(b, draws);
  Mat4 moved;
  const bool cameras = paused_blur::CameraMotion(play->data(), step, &moved);
  b.Play(valid, motion, cameras ? &moved : nullptr, step);
  Draws(b, draws);
  b.Play(valid, motion, &kStill, step);
}

std::vector<float> Pause(PausedBlur& b, const std::vector<Car>& cars, double yaw = 0.0) {
  std::vector<std::pair<uint32_t, const double*>> draws;
  for (size_t i = 0; i < cars.size(); ++i) draws.push_back({uint32_t(i + 1), cars[i].at});
  Draws(b, draws);
  std::vector<float> bank = BankAt({yaw, {}});
  b.Paused(bank.data());
  return bank;
}

void TestCameraMotion() {
  Mat4 moved;
  std::vector<float> bank = PlayBank({0.0, {3.0, 1.0, 2.0}}, {0.0, {2.5, 1.0, 2.0}}, {});
  Check(paused_blur::CameraMotion(bank.data(), 1.0 / 60.0, &moved), "two cameras are read");
  Near(moved.m[3][0], 0.5, "a camera that went 0.5 m: a point standing with the old one is 0.5 m on", 0.001);
  bank = PlayBank({}, {0.0, {-20.0, 0.0, 0.0}}, {});
  Check(!paused_blur::CameraMotion(bank.data(), 1.0 / 60.0, &moved), "a camera that jumped 20 m cut");
  bank = PlayBank({}, {90.0, {}}, {});
  Check(!paused_blur::CameraMotion(bank.data(), 1.0 / 60.0, &moved), "a camera that turned 90 degrees cut");
  bank = BankAt({});
  SetSlot(bank, 0, temporal::Identity());
  Check(!paused_blur::CameraMotion(bank.data(), 1.0 / 60.0, &moved), "no previous camera in c69");
}

// The case a player showed: straight and steady, the camera behind the car.
void TestSteadyDrive() {
  for (const double fps : {60.0, 144.0, 15.0}) {
    PausedBlur b;
    const std::vector<Car> cars = {{{0.0, -1.0, -6.0}, 40.0}};
    std::vector<float> play;
    Driving(b, 40.0, fps, cars, &play);
    Near(Length(play, 1, cars[0].at), 0.0, "play draws the followed car sharp", 0.1);
    const std::vector<float> paused = Pause(b, cars);
    Near(Length(paused, 1, cars[0].at), 0.0, "a steady drive with a following camera: the paused car is sharp", 0.5);
  }
}

// Every part's paused streak is what play drew for it in the frame read, at a 30 fps frame's length: the car that stopped
// hard while the camera went on, one coming the other way, one driving alongside, a parked one.
void TestAsPlayDrewIt() {
  const std::vector<Car> cars = {
      {{0.0, -1.0, -6.0}, 0.0}, {{-4.0, 0.0, -18.0}, -30.0}, {{4.0, 0.0, -12.0}, 25.0}, {{6.0, 0.0, -25.0}, 0.0}};
  for (const double fps : {60.0, 144.0, 15.0}) {
    for (const double turn : {0.0, 1.0}) {
      PausedBlur b;
      std::vector<float> play;
      Driving(b, 25.0, fps, cars, &play, turn);
      const std::vector<float> paused = Pause(b, cars);
      for (uint32_t id = 1; id <= 4; ++id) {
        double drawn[2];
        double kept[2];
        Streak(play, id, cars[id - 1].at, drawn);
        Streak(paused, id, cars[id - 1].at, kept);
        const double stretch = fps / 30.0;
        const double slack = 0.6 + 0.06 * std::hypot(drawn[0], drawn[1]) * stretch;  // a straight line through a turn
        Near(kept[0], drawn[0] * stretch, "the paused streak is play's, a 30 fps frame long (x)", slack);
        Near(kept[1], drawn[1] * stretch, "... (y)", slack);
        Check(std::hypot(kept[0], kept[1]) <= std::hypot(drawn[0], drawn[1]) * stretch + slack,
              "... and never longer than what play drew");
      }
      if (turn == 0.0) {
        Check(Length(paused, 1, cars[0].at) > 20.0, "a hard stop with the camera going on is a streak");
        Check(Length(paused, 2, cars[1].at) > 20.0, "an oncoming car keeps its streak");
        Near(Length(paused, 3, cars[2].at), 0.0, "a car driving alongside is sharp", 0.5);
      }
    }
  }
}

// Photo mode from another angle: the same movement in the world, one value while paused.
void TestPhotoAngle() {
  PausedBlur b;
  const std::vector<Car> cars = {{{0.0, -1.0, -6.0}, 0.0}};
  std::vector<float> play;
  Driving(b, 30.0, 60.0, cars, &play);
  const std::vector<float> turned = Pause(b, cars, 25.0);
  const std::vector<float> again = Pause(b, cars, 25.0);
  Check(std::memcmp(turned.data(), again.data(), turned.size() * sizeof(float)) == 0, "one value while paused");
  // the car stood and the camera went +x at 30 m/s: in the world, over a 30 fps frame, the car went -x by 1 m
  std::vector<float> want = BankAt({25.0, {}});
  SetSlot(want, 1, temporal::Mul(Drive(-1.0), Slot(want, 0)));
  double got[2];
  double expected[2];
  Streak(turned, 1, cars[0].at, got);
  Streak(want, 1, cars[0].at, expected);
  Near(got[0], expected[0], "from the photo camera: the streak of the movement past the play camera (x)", 0.5);
  Near(got[1], expected[1], "... (y)", 0.5);
}

// The part is followed through the world, where it went, not by how little it moved in the picture.
void TestFollowedCarIsFound() {
  PausedBlur b;
  const double step = 1.0 / 30.0;
  const double read[3] = {0.0, -1.0, -6.0};
  const double on[3] = {1.5, -1.0, -6.0};  // 45 m/s, a frame later
  Mat4 motion[paused_blur::kIds] = {};
  motion[1] = Drive(1.5);
  const Mat4 camera = Drive(-1.5);  // a camera that went the same way
  Draws(b, {{1, read}});
  b.Play(0b10, motion, &camera, step);
  Draws(b, {{1, on}});
  b.Play(0b10, motion, &kStill, step);
  b.EndFrame();
  b.NoteDraw(1u << 1, on);
  std::vector<float> bank = BankAt({});
  Check(b.Paused(bank.data()) == 1, "a followed car at 45 m/s is found 1.5 m on");
}

// A frame whose camera cut leaves nothing to trust.
void TestCameraCut() {
  PausedBlur b;
  const std::vector<Car> cars = {{{0.0, -1.0, -6.0}, 0.0}};
  std::vector<float> play;
  Driving(b, 600.0, 60.0, cars, &play);  // 10 m in a frame
  Near(Length(Pause(b, cars), 1, cars[0].at), 0.0, "after a camera cut the car is sharp");
}

// ---------------------------------------------------------------------------------------- one answer for a whole pause

using Draw = std::pair<uint32_t, const double*>;

// One paused frame: exactly these draws.
std::vector<float> Frame(PausedBlur& b, const std::vector<Draw>& draws, double yaw = 0.0, bool held = true) {
  b.EndFrame();
  for (const auto& [id, at] : draws) b.NoteDraw(1u << id, at);
  std::vector<float> bank = Bank(yaw);
  b.Paused(bank.data(), held);
  return bank;
}

constexpr double kFront[3] = {1.3, -0.6, -10.0};
constexpr double kRear[3] = {-1.3, -0.6, -10.0};
constexpr double kSide[3] = {13.0, 0.0, -15.0};     // a side pass's draw of the same ID
constexpr double kNear[3] = {1.9, -0.6, -10.0};     // no kept motion, 0.6 m from the front wheel
constexpr double kPiece[3] = {0.0, 0.4, -10.3};     // a piece of the body a nearer level of detail adds

// The body stopped hard (a streak), the front wheel and the rear wheel with streaks of their own.
void Crash(PausedBlur& b) {
  Mat4 motion[paused_blur::kIds] = {};
  motion[1] = Drive(0.5);
  motion[2] = Drive(0.3);
  motion[3] = Drive(0.1);
  Draws(b, {{1, kBody}, {2, kFront}, {3, kRear}});
  b.Play(0b1110, motion, &kStill, 1.0 / 30.0);
  Draws(b, {{1, kBody}, {2, kFront}, {3, kRear}});
  b.Play(0b1110, motion, &kStill, 1.0 / 30.0);
}

double Pixels(const std::vector<float>& bank, uint32_t id, const double* at) { return Length(bank, id, at); }

void TestChangingSet() {
  PausedBlur b;
  Crash(b);
  const std::vector<Draw> plain = {{1, kBody}, {2, kFront}, {3, kRear}};
  const std::vector<float> first = Frame(b, plain);
  Near(Pixels(first, 1, kBody), 32.0, "the body has its streak", 0.2);
  Near(Pixels(first, 2, kFront), 19.2, "the front wheel its own", 0.2);
  const std::vector<std::vector<Draw>> sets = {
      // a side pass draws the wheel's ID elsewhere, twice as often as the wheel is drawn
      {{1, kBody}, {2, kFront}, {2, kSide}, {2, kSide}, {3, kRear}},
      // the level of detail changes: more pieces, most of them not at the part's own place
      {{1, kPiece}, {1, kPiece}, {1, kBody}, {2, kFront}, {3, kRear}},
      // another order
      {{3, kRear}, {2, kFront}, {1, kBody}},
      {{1, kBody}, {2, kFront}, {2, kNear}, {2, kNear}, {3, kRear}},
  };
  bool same = true;
  bool old_same = true;
  for (int frame = 0; frame < 40; ++frame) {
    const std::vector<float> bank = Frame(b, sets[frame % sets.size()]);
    same = same && std::memcmp(bank.data(), first.data(), bank.size() * sizeof(float)) == 0;
  }
  Check(same, "the same constants on 40 paused frames whose set of draws changes");
  for (int frame = 0; frame < 8; ++frame) {
    const std::vector<float> bank = Frame(b, sets[frame % sets.size()], 0.0, false);
    old_same = old_same && std::memcmp(bank.data(), first.data(), bank.size() * sizeof(float)) == 0;
  }
  Check(!old_same, "... which the old rule, matched by the middles each frame, does not give (the comparison switch)");
}

// Two wheels drawn under one ID, in changing numbers.
void TestTwoWheelsOneId() {
  PausedBlur b;
  Crash(b);
  const std::vector<float> first = Frame(b, {{2, kFront}, {2, kRear}});
  bool same = true;
  for (int frame = 0; frame < 20; ++frame) {
    std::vector<Draw> draws = {{2, kRear}};
    for (int i = 0; i <= frame % 3; ++i) draws.push_back({2, i % 2 ? kRear : kFront});
    draws.push_back({2, kFront});
    const std::vector<float> bank = Frame(b, draws);
    same = same && std::memcmp(bank.data(), first.data(), bank.size() * sizeof(float)) == 0;
  }
  Check(same, "two wheels under one ID: one answer whichever is drawn more");
}

// Parts leave the picture and come back; a part with no motion stands 0.6 m from one that has.
void TestLeavesAndReturns() {
  PausedBlur b;
  Crash(b);
  const std::vector<float> first = Frame(b, {{1, kBody}, {2, kFront}, {3, kRear}, {4, kNear}});
  Near(Pixels(first, 4, kNear), 0.0, "a part with no kept motion has none");
  std::vector<float> without = Frame(b, {{1, kBody}, {3, kRear}, {4, kNear}});
  Near(Pixels(without, 4, kNear), 0.0, "... and does not take its neighbour's while the neighbour is not drawn");
  Near(Pixels(without, 1, kBody), 32.0, "the parts still drawn keep theirs", 0.2);
  const std::vector<float> back = Frame(b, {{1, kBody}, {2, kFront}, {3, kRear}, {4, kNear}});
  Check(std::memcmp(back.data(), first.data(), back.size() * sizeof(float)) == 0, "a part that comes back has its streak again");
}

// The photo camera swings around for many frames while the IDs are handed out in another order each frame.
void TestSwingAndIdOrder() {
  PausedBlur b;
  Crash(b);
  Frame(b, {{1, kBody}, {2, kFront}, {3, kRear}});
  bool same = true;
  for (int frame = 0; frame < 90; ++frame) {
    const uint32_t ids[3] = {uint32_t(1 + frame % 5), uint32_t(7 + frame % 3), uint32_t(11 + frame % 7)};
    const double yaw = frame * 4.0;
    const std::vector<float> got = Frame(b, {{ids[0], kBody}, {ids[1], kFront}, {ids[2], kRear}, {ids[1], kSide}}, yaw);
    PausedBlur clean;
    Crash(clean);
    const std::vector<float> want = Frame(clean, {{ids[0], kBody}, {ids[1], kFront}, {ids[2], kRear}}, yaw);
    for (uint32_t i = 0; i < 3; ++i) {
      const uint32_t slot = (cut::kBlurFirstRegister + 4 * ids[i]) * 4;
      same = same && std::memcmp(got.data() + slot, want.data() + slot, 16 * sizeof(float)) == 0;
    }
  }
  Check(same, "over 90 frames of a swinging camera and reshuffled IDs every part keeps its answer");
}

// One frame of play between two menus moves the car: the next pause finds the parts' places again.
void TestPlaceAfterPlayGoesOn() {
  PausedBlur b;
  Crash(b);
  Frame(b, {{1, kBody}});
  const double on[3] = {0.8, 0.0, -10.0};
  Mat4 motion[paused_blur::kIds] = {};
  Draws(b, {{1, on}});
  b.Play(0, motion, &kStill, 1.0 / 30.0);
  Check(Pixels(Frame(b, {{1, on}}), 1, on) > 20.0, "the next pause holds the part where it stands now");
}

// A body as the game draws it: many pieces around the car and none at its middle, its wheels' places under its ID too,
// draws with an empty world matrix and draws of something that still moves.
void TestBodyOfManyPieces() {
  static constexpr double kPieces[8][3] = {{-1.4, 0.0, -10.0}, {1.4, 0.0, -10.0},  {0.0, 1.3, -10.0},  {0.0, -1.3, -10.0},
                                           {0.0, 0.0, -8.6},   {0.0, 0.0, -11.4},  {1.3, 0.9, -10.9},  {-1.3, -0.9, -9.1}};
  static constexpr double kEmpty[3] = {0.0, 0.0, 0.0};
  double moving[3] = {30.0, 0.0, -40.0};
  // Piece p drawn `count[p]` times under the body's ID, the wheels under their own and `under` times under the body's.
  const auto draws = [&](const std::vector<int>& count, uint32_t body, uint32_t front, uint32_t rear, int under) {
    std::vector<Draw> out;
    for (size_t p = 0; p < count.size(); ++p) {
      for (int i = 0; i < count[p]; ++i) out.push_back({body, kPieces[p]});
    }
    for (int i = 0; i < 6; ++i) out.push_back({body, kEmpty});
    out.push_back({body, moving});
    for (int i = 0; i < under; ++i) out.push_back({body, kFront});
    out.push_back({front, kFront});
    out.push_back({rear, kRear});
    return out;
  };
  const std::vector<int> all(8, 3);
  PausedBlur b;
  Mat4 motion[paused_blur::kIds] = {};
  motion[1] = Drive(0.5);
  motion[2] = Drive(0.3);
  motion[3] = Drive(0.1);
  for (int i = 0; i < 2; ++i) {
    b.EndFrame();
    for (const auto& [id, at] : draws(all, 1, 2, 3, 1)) b.NoteDraw(1u << id, at);
    b.Play(0b1110, motion, &kStill, 1.0 / 30.0);
  }
  const std::vector<float> first = Frame(b, draws(all, 1, 2, 3, 1));
  const double body = Pixels(first, 1, kBody);
  const double front = Pixels(first, 2, kFront);
  Check(body > 25.0 && front > 12.0 && front < 25.0, "the body of many pieces and its wheel have their own streaks");
  bool same = true;
  for (int frame = 0; frame < 60; ++frame) {
    // Other pieces, in other numbers, the wheel's place under the body's ID often: the middle moves by more than a metre.
    std::vector<int> count(8, 0);
    for (int p = 0; p < 8; ++p) count[p] = (frame + p) % 4 == 0 ? 0 : 1 + (frame * (p + 1)) % 7;
    moving[0] += 0.3;
    const uint32_t ids[3] = {uint32_t(1 + frame % 4), uint32_t(9 + frame % 3), uint32_t(15 + frame % 5)};
    const std::vector<float> got = Frame(b, draws(count, ids[0], ids[1], ids[2], frame % 9));
    same = same && std::fabs(Pixels(got, ids[0], kBody) - body) < 0.01 && std::fabs(Pixels(got, ids[1], kFront) - front) < 0.01;
  }
  Check(same, "60 paused frames of changing pieces and IDs: body and wheel keep their streaks");
  // Another level of detail: one piece that was never drawn, at the car's own place.
  static constexpr double kCoarse[3] = {0.1, 0.2, -10.1};
  const std::vector<float> lod = Frame(b, {{1, kCoarse}, {2, kFront}, {3, kRear}});
  Check(Pixels(lod, 1, kBody) > 25.0, "a body that shares no place with itself is still found");
}

// Taking the middle of a part's draws leaves each draw's place as it was: a second look at the frame sees the same places.
void TestPlacesStayTogether() {
  static constexpr double kFar[3] = {-7.0, 3.0, -30.0};
  static constexpr double kAway[3] = {9.0, -2.0, -4.0};
  for (const bool held : {true, false}) {
    PausedBlur b;
    Crash(b);
    Frame(b, {{1, kFar}, {1, kAway}, {1, kBody}}, 0.0, held);
    const std::string seen = b.Describe();
    Check(seen.find("(0.00,0.00,-10.00)x1") != std::string::npos && seen.find("(-7.00,3.00,-30.00)x1") != std::string::npos &&
              seen.find("(9.00,-2.00,-4.00)x1") != std::string::npos,
          std::string(held ? "new" : "old") + " rule: the frame's draws are still where they stood after it: " + seen);
  }
}

// What a paused frame costs with much in view: every ID drawing many places, at twenty of them, at the most a part
// keeps, and at 174 (4000 places in all). Comparing all places with all took 100 ms and more there; the limits are wide
// of a busy machine.
void TestPausedCost() {
  for (const auto& [each, limit] : {std::pair<int, double>{20, 2.0}, {174, 10.0}, {int(paused_blur::kMaxDraws), 25.0}}) {
    PausedBlur b;
    std::vector<std::array<double, 3>> places;
    for (uint32_t k = 1; k < paused_blur::kIds; ++k) {
      for (int i = 0; i < each; ++i) places.push_back({3.0 * k + 0.2 * (i % 8), 0.2 * (i / 64), -20.0 - 0.2 * (i / 8 % 8)});
    }
    const auto draw = [&] {
      b.EndFrame();
      for (size_t i = 0; i < places.size(); ++i) b.NoteDraw(1u << (1 + i / size_t(each)), places[i].data());
    };
    Mat4 motion[paused_blur::kIds] = {};
    for (uint32_t k = 1; k < paused_blur::kIds; ++k) motion[k] = Drive(0.5);
    for (int frame = 0; frame < 2; ++frame) {
      draw();
      b.Play(0xfffffe, motion, &kStill, 1.0 / 60.0);
    }
    std::vector<float> bank = Bank();
    draw();
    Check(b.Paused(bank.data()) == 23, "23 parts of many places found");
    double best = 1e9;
    for (int frame = 0; frame < 8; ++frame) {
      draw();
      bank = Bank();
      const auto start = std::chrono::steady_clock::now();
      b.Paused(bank.data());
      best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    std::printf("A paused frame with 23 parts of %d places each: %.3f ms\n", each, best);
    Check(best < limit, "a paused frame of " + std::to_string(each) + " places a part costs under " + std::to_string(limit) + " ms");
  }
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
    b.Play(0xfffffe, motion, &kStill, 1.0 / 60.0);
    in_play += std::chrono::steady_clock::now() - start;
  }
  Check(b.middles() == 0, "100 frames of play work out no part middles");
  std::printf("Play with 23 parts of %zu draws each: %lld ns a frame\n", paused_blur::kMaxDraws,
              static_cast<long long>(in_play.count() / kFrames));

  std::vector<float> bank = Bank();
  b.EndFrame();
  for (uint32_t k = 1; k < paused_blur::kIds; ++k) b.NoteDraw(1u << k, places[k]);
  Check(b.Paused(bank.data()) == 23, "23 parts found");
  Check(b.middles() == 69, "the first paused frame: 23 middles for each of two kept frames and its own");
  b.Paused(bank.data());
  Check(b.middles() == 69, "a later paused frame of the same draws: none");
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
  Check(paused_blur::Collects(true, false), "the streak is kept: the vehicles' draws are collected");
  Check(paused_blur::Collects(false, true), "the motion blur's log is on: collected too, to count the vehicles");
  Check(!paused_blur::Collects(false, false), "neither: nothing is collected");
}

// A paused car keeps the streak it had, the same on every frame of the pause.
void TestDefault() {
  const auto header = std::filesystem::path(__FILE__).parent_path() / ".." / "settings" / "generated" / "settings_gpu.h";
  std::ifstream file(header, std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  Check(text.find("REX_SETTING(bool, mcla_gpu_pause_car_blur_keep, true,") != std::string::npos,
        "the paused streak is on by default");
}

// A place that is not a number is kept and looked up without harm, and is near nothing.
void TestPlaceNotANumber() {
  paused_blur::PlaceTable table;
  table.Clear();
  const double nan = std::numeric_limits<double>::quiet_NaN();
  table.Add({nan, 0.0, 0.0}, 1);
  table.Add({0.0, 0.0, 0.0}, 2);
  Check(table.Near({0.0, 0.0, 0.0}) == 2, "a place that is not a number is near no other");
  Check(table.Near({nan, nan, nan}) == 0, "... and nothing is near it");
}

}  // namespace

int main() {
  TestDefault();
  TestStreakIsKept();
  TestShutter();
  TestFastCar();
  TestWheel();
  TestOrder();
  TestOneFrameBetweenMenus();
  TestTeleport();
  TestCost();
  TestChangingSet();
  TestTwoWheelsOneId();
  TestLeavesAndReturns();
  TestSwingAndIdOrder();
  TestPlaceAfterPlayGoesOn();
  TestBodyOfManyPieces();
  TestPlacesStayTogether();
  TestPausedCost();
  TestOption();
  TestCameraMotion();
  TestSteadyDrive();
  TestAsPlayDrewIt();
  TestPhotoAngle();
  TestCameraCut();
  TestFollowedCarIsFound();
  TestPlaceNotANumber();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
