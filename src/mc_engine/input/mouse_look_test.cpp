// A check of mouse look's and keyboard steering's pure rules (mouse_look_core.h) that needs no game: the raw delta sum, the relative-mode gate, the look angles and their
// return behind the car, the sensitivity rule, the steering ramp.
//   cmake --build <dir> --target larecomp_mouse_look_test, then run it (exit 0 = passed).
// Or by hand: clang++ -std=c++20 -I src/mc_engine src/mc_engine/input/mouse_look_test.cpp -o mouse_look_test

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "mouse_look_core.h"
#include "mc_engine/camera/camera_orbit_core.h"

namespace {

using namespace larecomp::mouselook;

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAILED line %d: %s\n", line, what);
    }
}
#define CHECK(cond) Check((cond), #cond, __LINE__)

bool Near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

void TestCaptureFocus() {
    CHECK(!CaptureFocus(false, false, false));
    CHECK(!CaptureFocus(false, false, true));
    CHECK(!CaptureFocus(false, true, false));
    CHECK(CaptureFocus(false, true, true));
    CHECK(CaptureFocus(true, false, false));
    CHECK(CaptureFocus(true, true, true));
}

void TestLookWakes() {
    CHECK(!LookWakes(false, 100.0f, 0.0f));
    CHECK(!LookWakes(true, 0.0f, 0.0f) && !LookWakes(true, 1.0f, 0.0f) && !LookWakes(true, -2.0f, 0.0f));
    CHECK(!LookWakes(true, 0.0f, 2.0f) && !LookWakes(true, 2.0f, 2.0f) && !LookWakes(true, 2.999f, 0.0f));
    CHECK(LookWakes(true, 3.0f, 0.0f) && LookWakes(true, -3.0f, 0.0f) && LookWakes(true, 0.0f, -3.0f));
    CHECK(LookWakes(true, 3.0f, 2.0f) && LookWakes(true, 80.0f, -20.0f));
    CHECK(!LookWakes(true, std::numeric_limits<float>::quiet_NaN(), 100.0f));
    CHECK(!LookWakes(true, 100.0f, -std::numeric_limits<float>::infinity()));
    CHECK(!LookWakeRecent(1000, 0) && !LookWakeRecent(1000, 2000) && LookWakeRecent(1000, 1000));
    CHECK(LookWakeRecent(1000 + 150'000'000, 1000) && !LookWakeRecent(1000 + 150'000'001, 1000));
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The delta sum
// ---------------------------------------------------------------------------------------------------------------------------------
void TestDeltaSum() {
    DeltaSum s;
    float dx = 1.0f, dy = 1.0f;
    s.Take(dx, dy);
    CHECK(dx == 0.0f && dy == 0.0f);  // nothing added: nothing taken

    s.Add(3.0f, -2.0f);
    s.Add(4.0f, 5.0f);
    s.Take(dx, dy);
    CHECK(dx == 7.0f && dy == 3.0f);
    s.Take(dx, dy);
    CHECK(dx == 0.0f && dy == 0.0f);  // taken once: exchange(0)

    // Fractions add up (a window whose pixel density is not 1 reports fractional counts): ten times 0.3 is 3.0, not 0 and not 10 times a rounded value.
    for (int i = 0; i < 10; ++i) s.Add(0.3f, -0.3f);
    s.Take(dx, dy);
    CHECK(Near(dx, 3.0, 0.02) && Near(dy, -3.0, 0.02));

    s.Add(5.0f, 5.0f);
    s.Clear();
    s.Take(dx, dy);
    CHECK(dx == 0.0f && dy == 0.0f);

    // The UI thread adds while the game thread takes: nothing is lost and nothing counted twice.
    DeltaSum shared;
    std::atomic<bool> go{false};
    constexpr int kEvents = 20000;
    std::thread ui([&] {
        while (!go.load()) {}
        for (int i = 0; i < kEvents; ++i) shared.Add(1.0f, -2.0f);
    });
    double sum_x = 0.0, sum_y = 0.0;
    go.store(true);
    for (int i = 0; i < 2000; ++i) {
        float x = 0.0f, y = 0.0f;
        shared.Take(x, y);
        sum_x += x;
        sum_y += y;
    }
    ui.join();
    float x = 0.0f, y = 0.0f;
    shared.Take(x, y);
    sum_x += x;
    sum_y += y;
    CHECK(Near(sum_x, double(kEvents), 0.5) && Near(sum_y, -2.0 * kEvents, 0.5));
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The sensitivity rule
// ---------------------------------------------------------------------------------------------------------------------------------
void TestSensitivityRule() {
    constexpr double kTwoPi = 6.283185307179586;
    CHECK(kLookRadiansPerCount == 0.0035);
    CHECK(float(kLookRadiansPerCount) == LookParams{}.sens);  // the parameters' default is the rule's

    // 1795 counts are a full circle at the default.
    const double counts_per_circle = kTwoPi / kLookRadiansPerCount;
    CHECK(Near(counts_per_circle, 1795.0, 1.0));
    // ... which is the distance on the desk the header gives (cm = counts / DPI * 2.54).
    CHECK(Near(counts_per_circle / 400.0 * 2.54, 11.4, 0.1));
    CHECK(Near(counts_per_circle / 800.0 * 2.54, 5.7, 0.05));
    CHECK(Near(counts_per_circle / 1600.0 * 2.54, 2.85, 0.05));
    // A quick glance to the side (90 degrees).
    CHECK(Near(RadiansFor(449.0, kLookRadiansPerCount), kTwoPi / 4.0, 0.002));
    // The same hand movement turns twice as far on a mouse with twice the DPI, and the sensitivity row halves it back.
    CHECK(Near(RadiansFor(1600.0, 0.0035), RadiansFor(800.0, 0.007), 1e-12));
    // The rows' values are radians per count: the middle one is the default.
    const double rows[] = {0.0015, 0.0025, 0.0035, 0.005, 0.007, 0.01};
    CHECK(rows[2] == kLookRadiansPerCount);

    // The mouse moved right turns the view right: the game's yaw swings the view left for a positive angle, so the counts change sign;
    // down stays down.
    CHECK(LookCountsX(100.0f) == -100.0f && LookCountsX(-3.5f) == 3.5f);
    CHECK(LookCountsY(100.0f) == 100.0f && LookCountsY(-3.5f) == -3.5f);
    {
        LookState right;
        StepLook(right, true, LookCountsX(100.0f), LookCountsY(0.0f), 1.0f / 60.0f, LookParams{});
        CHECK(right.yaw < 0.0f);
    }

    // One step of the look: dx counts turn the view by dx * sens, for any frame time.
    for (float dt : {1.0f / 30.0f, 1.0f / 60.0f, 1.0f / 240.0f}) {
        LookState s;
        LookParams p;
        StepLook(s, true, 100.0f, 0.0f, dt, p);
        CHECK(Near(s.yaw, 0.35, 1e-5) && s.pitch == 0.0f);
    }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The look angles
// ---------------------------------------------------------------------------------------------------------------------------------
void TestLookAngles() {
    LookParams p;
    LookState s;
    // Motion turns the view; pitch follows dy; the signs are plain.
    StepLook(s, true, 100.0f, -20.0f, 1.0f / 60.0f, p);
    CHECK(s.yaw > 0.0f && s.pitch < 0.0f);
    CHECK(Near(s.yaw, 0.35, 1e-5) && Near(s.pitch, -0.07, 1e-5));
    CHECK(s.idle == 0.0f);

    // Inversion flips the axis, not the other.
    LookParams inv = p;
    inv.invert_y = true;
    LookState t;
    StepLook(t, true, 100.0f, -20.0f, 1.0f / 60.0f, inv);
    CHECK(Near(t.yaw, 0.35, 1e-5) && Near(t.pitch, 0.07, 1e-5));
    inv.invert_x = true;
    LookState u;
    StepLook(u, true, 100.0f, -20.0f, 1.0f / 60.0f, inv);
    CHECK(Near(u.yaw, -0.35, 1e-5) && Near(u.pitch, 0.07, 1e-5));

    // The old path keeps the old limits (pi yaw, 0.70 pitch); the boom path applies the pad's pair.
    LookState old;
    StepLook(old, true, 500.0f, 1000000.0f, 1.0f / 60.0f, p);
    CHECK(Near(old.yaw, 1.75, 1e-5) && Near(old.pitch, 0.70, 1e-6));
    StepLook(old, true, -1000.0f, -2000000.0f, 1.0f / 60.0f, p);
    CHECK(Near(old.yaw, -1.75, 1e-5) && Near(old.pitch, -0.70, 1e-6));

    // An asymmetric pad pair catches a swapped clamp: positive yaw stops at the left limit, negative at the right.
    LookParams pad = p;
    ApplyLookLimits(pad, ResolvePadLookLimits(true, 1.30f, 0.90f, 0.15f, 0.08f));
    LookState big;
    StepLook(big, true, 1000000.0f, 1000000.0f, 1.0f / 60.0f, pad);
    CHECK(Near(big.yaw, 1.30, 1e-6) && Near(big.pitch, 0.08, 1e-6));
    StepLook(big, true, -2000000.0f, -2000000.0f, 1.0f / 60.0f, pad);
    CHECK(Near(big.yaw, -0.90, 1e-6) && Near(big.pitch, -0.15, 1e-6));
    // A yaw already outside the limit is brought back to it on the next move.
    LookState spin;
    spin.yaw = 3.0f;
    StepLook(spin, true, 100.0f, 0.0f, 1.0f / 60.0f, pad);
    CHECK(Near(spin.yaw, 1.30, 1e-6));

    // A single count is real motion (a raw sensor does not jitter): it resets the idle clock. Under half a count (a fractional leftover) is not.
    LookState idle;
    idle.idle = 0.2f;
    StepLook(idle, true, 1.0f, 0.0f, 1.0f / 60.0f, p);
    CHECK(idle.idle == 0.0f);
    idle.idle = 0.2f;
    StepLook(idle, true, 0.2f, 0.1f, 1.0f / 60.0f, p);
    CHECK(idle.idle > 0.2f);
}

void TestPadLimitResolution() {
    PadLookLimits d = ResolvePadLookLimits(false, 1.0f, 1.0f, 0.20f, 0.12f);
    CHECK(Near(d.yaw_limit_left, 1.25, 1e-6) && Near(d.yaw_limit_right, 1.25, 1e-6));
    CHECK(Near(d.pitch_limit_up, 0.20, 1e-6) && Near(d.pitch_limit_down, 0.12, 1e-6));
    d = ResolvePadLookLimits(true, 0.0f, NAN, 1e-30f, 50.0f);
    CHECK(Near(d.yaw_limit_left, 1.25, 1e-6) && Near(d.yaw_limit_right, 1.25, 1e-6));
    CHECK(Near(d.pitch_limit_up, 0.10, 1e-6) && Near(d.pitch_limit_down, 0.10, 1e-6));
    d = ResolvePadLookLimits(true, 0.05f, 3.14159265f, 0.04f, 3.2f);
    CHECK(Near(d.yaw_limit_left, 0.05, 1e-6) && Near(d.yaw_limit_right, 3.14159265, 1e-5));
    CHECK(Near(d.pitch_limit_up, 0.10, 1e-6) && Near(d.pitch_limit_down, 0.10, 1e-6));
}

void TestPadTuneAndLift() {
    PadTuneFields tunes[3] = {};
    tunes[0].complete = true;
    tunes[0].pan_left = 1.10f; tunes[0].pan_right = 0.95f;
    tunes[0].limit_up = 0.12f; tunes[0].limit_down = 0.09f; tunes[0].lerp = 0.10f;
    tunes[1].complete = true;
    tunes[1].pan_left = 1.30f; tunes[1].pan_right = 1.05f;
    tunes[1].limit_up = 0.20f; tunes[1].limit_down = 0.16f; tunes[1].lerp = 0.35f;
    tunes[2].complete = false;
    tunes[2].pan_left = 0.7f; tunes[2].pan_right = 0.8f; tunes[2].limit_up = 0.5f; tunes[2].limit_down = 0.5f;
    const PadLookTune t = ResolveNewestPadTune(tunes, 3);
    CHECK(Near(t.limits.yaw_limit_left, 1.30, 1e-6) && Near(t.limits.yaw_limit_right, 1.05, 1e-6));
    CHECK(Near(t.limits.pitch_limit_up, 0.20, 1e-6) && Near(t.limits.pitch_limit_down, 0.16, 1e-6));
    CHECK(Near(t.lerp, 0.35, 1e-6));
    // A newer tune with a corrupt lerp still supplies its limits, with the default lerp.
    tunes[1].lerp = 1.5f;
    const PadLookTune fallback = ResolveNewestPadTune(tunes, 2);
    CHECK(Near(fallback.limits.pitch_limit_up, 0.20, 1e-6) && Near(fallback.lerp, 0.2, 1e-6));
    const PadLookTune empty = ResolveNewestPadTune(tunes + 2, 1);
    CHECK(Near(empty.limits.pitch_limit_up, 0.10, 1e-6) && Near(empty.lerp, 0.2, 1e-6));
}

// The look as the game runs it on a chase camera: all round, the delay of 1.5 s, the calm swing.
LookParams Chase() {
    LookParams p;
    ApplyLookLimits(p, MouseLookLimitsForRig(PadLookTune{}, 3));
    return p;
}
void Still(LookState& s, const LookParams& p, float seconds, float dt = 1.0f / 60.0f, bool engaged = true) {
    for (int i = 0, n = int(seconds / dt + 0.5f); i < n; ++i) StepLook(s, engaged, 0.0f, 0.0f, dt, p);
}
void Turn(LookState& s, const LookParams& p, float yaw, float pitch) {
    StepLook(s, true, (yaw - s.yaw) / p.sens, (pitch - s.pitch) / p.sens, 1.0f / 60.0f, p);
}

void TestRange() {
    const PadLookTune tune;
    const LookParams p = Chase();
    LookState s;
    float last = 0.0f, travelled = 0.0f;
    for (int i = 0; i < 400; ++i) {  // 400 moves of 10 counts: more than two full turns, no stop anywhere
        StepLook(s, true, 10.0f, 0.0f, 1.0f / 60.0f, p);
        travelled += float(std::fabs(std::remainder(double(s.yaw - last), 2.0 * kPiD)));
        last = s.yaw;
        CHECK(std::fabs(s.yaw) <= float(kPiD) + 1e-4f);
    }
    CHECK(Near(travelled, 14.0, 1e-2));
    StepLook(s, true, 0.0f, 100000.0f, 1.0f / 60.0f, p);
    CHECK(Near(s.pitch, 0.70, 1e-5));
    StepLook(s, true, 0.0f, -200000.0f, 1.0f / 60.0f, p);
    CHECK(Near(s.pitch, -0.70, 1e-5));
    for (int rig : {2, 4}) CHECK(MouseLookLimitsForRig(tune, rig).yaw_limit_left > 3.14f);
    CHECK(Near(MouseLookLimitsForRig(tune, 0).yaw_limit_left, kBumperYawLimit, 1e-6));
    CHECK(Near(MouseLookLimitsForRig(tune, 1).yaw_limit_left, tune.inplace_limits.yaw_limit_left, 1e-6));
    for (int rig : {0, 1}) CHECK(Near(MouseLookLimitsForRig(tune, rig).pitch_limit_down, 0.40, 1e-6));
    // Up is a limit of its own in the cockpit only.
    CHECK(Near(MouseLookLimitsForRig(tune, 1).pitch_limit_up, 0.20, 1e-6));
    CHECK(Near(MouseLookLimitsForRig(tune, 0).pitch_limit_up, 0.40, 1e-6));
    // A mouse pushed far away in the cockpit stops at the upper limit, pulled back at the lower one.
    LookParams cockpit;
    ApplyLookLimits(cockpit, MouseLookLimitsForRig(tune, 1));
    LookState head;
    StepLook(head, true, 0.0f, -10000.0f, 1.0f / 60.0f, cockpit);
    CHECK(Near(head.pitch, -0.20, 1e-6));
    StepLook(head, true, 0.0f, 10000.0f, 1.0f / 60.0f, cockpit);
    CHECK(Near(head.pitch, 0.40, 1e-6));
    // The game's button actions: down when the two bytes differ by the top bit's worth.
    CHECK(ActionDown(255, 0) && ActionDown(0, 255) && ActionDown(128, 0));
    CHECK(!ActionDown(0, 0) && !ActionDown(255, 255) && !ActionDown(127, 0));
}

void TestParked() {
    LookParams p = Chase();
    p.parked = true;
    LookState s;
    Turn(s, p, 3.0f, 0.3f);
    const float yaw = s.yaw, pitch = s.pitch;
    Still(s, p, 300.0f);
    CHECK(s.yaw == yaw && s.pitch == pitch);  // minutes: it stays exactly
    // Setting off: nothing moves for the delay, then the swing starts from rest.
    p.parked = false;
    Still(s, p, 1.45f);
    CHECK(s.yaw == yaw && s.pitch == pitch);
    Still(s, p, 0.1f);
    CHECK(s.yaw < yaw && s.yaw > yaw - 0.02f);
    Still(s, p, 2.5f);
    CHECK(s.yaw == 0.0f && s.pitch == 0.0f);
    // Stopping in the middle of a swing brakes it, and it stays there.
    Turn(s, p, -3.0f, 0.0f);
    Still(s, p, 1.5f + 0.8f);
    CHECK(s.swinging);
    const float mid = s.yaw;
    p.parked = true;
    Still(s, p, 0.5f);
    CHECK(!s.swinging && s.yaw > mid && s.yaw < -0.3f);
    const float held = s.yaw;
    Still(s, p, 60.0f);
    CHECK(s.yaw == held);
    p.parked = false;
    Still(s, p, 1.45f);
    CHECK(s.yaw == held);  // the delay again
}

struct Swing { float step = 0.0f, speed_step = 0.0f, peak = 0.0f, seconds = 0.0f; };
// A whole swing from `from` radians of yaw: the largest change in angle and in turning speed (rad/s) from one frame to the next, the
// peak speed and the time it takes. `path` gets the angle at every quarter second.
Swing RunSwing(float from, float pitch, float fps, float rate, std::vector<float>* path = nullptr) {
    LookParams p = Chase();
    p.return_rate = rate;
    LookState s;
    Turn(s, p, from, pitch);
    const float dt = 1.0f / fps;
    Still(s, p, 1.5f - dt, dt);
    Swing out;
    const float yaw0 = s.yaw, pitch0 = s.pitch;  // 180 degrees wraps to either side
    float prev = s.yaw, prev_speed = 0.0f, t = 0.0f, next = 0.0f;
    for (int i = 0; i < int(12.0f * fps) && (s.yaw != 0.0f || s.pitch != 0.0f); ++i) {
        if (path && t >= next - 0.5f * dt) { path->push_back(s.yaw); next += 0.25f; }
        StepLook(s, true, 0.0f, 0.0f, dt, p);
        t += dt;
        const float step = std::fabs(s.yaw - prev), speed = step / dt;
        out.step = std::max(out.step, step);
        out.speed_step = std::max(out.speed_step, std::fabs(speed - prev_speed));
        out.peak = std::max(out.peak, speed);
        CHECK(std::fabs(s.yaw) <= std::fabs(prev) + 1e-6f);       // the short way, never past
        CHECK(Near(s.pitch * yaw0, s.yaw * pitch0, 1e-4));           // up and down arrive with the turn
        prev = s.yaw;
        prev_speed = speed;
        out.seconds = t;
    }
    CHECK(s.yaw == 0.0f && s.pitch == 0.0f);
    out.speed_step = std::max(out.speed_step, prev_speed);
    return out;
}

void TestSwing() {
    std::printf("swing: from(deg) fps  seconds  peak(rad/s)  max step(rad)  max speed step(rad/s)\n");
    const float degrees[] = {180.0f, 90.0f, 45.0f, 10.0f};
    for (float deg : degrees) {
        const float a = deg * float(kPiD) / 180.0f;
        for (float fps : {30.0f, 60.0f, 144.0f}) {
            const Swing w = RunSwing(a, 0.3f, fps, 4.0f);
            std::printf("       %5.0f %5.0f %8.3f %12.3f %14.4f %22.4f\n", deg, fps, w.seconds, w.peak, w.step, w.speed_step);
            CHECK(w.peak <= kSwingMaxSpeed + 0.01f);
            CHECK(w.step <= kSwingMaxSpeed / fps + 1e-4f);
            // Turning speed changes by at most 7 rad/s in a second, start and end included: no jump.
            CHECK(w.speed_step <= 7.0f / fps + 0.02f);
            CHECK(Near(w.seconds, SwingSeconds(std::max(a, 0.3f), 4.0f), 2.0f / fps + 0.02f));
        }
    }
    CHECK(RunSwing(float(kPiD) - 0.001f, 0.0f, 60, 4).seconds > 1.5f && SwingSeconds(float(kPiD), 4) <= 2.0f);
    CHECK(SwingSeconds(float(kPiD) / 4, 4) >= 0.8f && SwingSeconds(float(kPiD) / 4, 4) <= 1.0f);
    // From either side and straight ahead of the car.
    for (float a : {-3.1f, -1.7f, 0.2f, 2.4f, 3.14f}) CHECK(RunSwing(a, -0.2f, 60, 4).seconds > 0.6f);
    // The same path at every frame rate.
    std::vector<float> at30, at60, at144;
    RunSwing(3.0f, 0.3f, 30, 4, &at30);
    RunSwing(3.0f, 0.3f, 60, 4, &at60);
    RunSwing(3.0f, 0.3f, 144, 4, &at144);
    CHECK(at30.size() >= 7 && at60.size() >= 7 && at144.size() >= 7);
    std::printf("swing from 3.0 rad, every 0.25 s:");
    for (size_t i = 0; i < std::min({at30.size(), at60.size(), at144.size()}); ++i) {
        std::printf(" %.3f", at60[i]);
        CHECK(Near(at30[i], at60[i], 0.09) && Near(at144[i], at60[i], 0.09));
    }
    std::printf("\n");
    // RECENTER SPEED: faster steps are faster and still start and end gently; the slow ones are slower.
    float last = 100.0f;
    for (float rate : {1.0f, 2.0f, 4.0f, 8.0f, 16.0f}) {
        const Swing w = RunSwing(3.0f, 0.0f, 60, rate);
        CHECK(w.seconds < last);
        CHECK(w.speed_step <= 7.0f * (rate / 4.0f) / 60.0f + 0.02f);
        last = w.seconds;
    }
}

// A controller's Look Back after the mouse turned the view: the controller becomes the device in use, and the release must still show the
// view where the mouse left it. Each tick is the camera's own call, StepLookWithLookBack.
void TestLookBackKeep() {
    const float dt = 1.0f / 60.0f;
    LookParams p;
    p.sens = 0.0034f;
    p.yaw_limit_left = p.yaw_limit_right = 3.14f;
    p.pitch_limit_up = p.pitch_limit_down = 1.0f;
    p.return_delay = 2.0f;
    p.parked = true;
    LookState s;
    LookBackKeep k;
    // `alone`: with the mouse off, the controller is the only reason.
    auto tick = [&](bool held, bool engaged, bool stick, float dx, bool alone = true) {
        StepLookWithLookBack(s, k, held, engaged, !engaged && alone, stick, dx, 0.0f, dt, p);
    };
    auto run = [&](int ticks, bool held = false, bool alone = true) {
        for (int i = 0; i < ticks; ++i) tick(held, false, false, 0.0f, alone);
    };
    auto turn = [&] {
        s = {};
        k = {};
        p.parked = true;
        tick(false, true, false, 400.0f);
    };
    turn();
    const float left = s.yaw;
    CHECK(left > 1.0f);
    run(3);  // the device changes before the button is read
    CHECK(s.yaw != left);  // the swing has started
    run(120, true);
    const float kept = s.yaw;
    CHECK(kept == left);  // and is undone
    run(600);
    CHECK(s.yaw == kept);
    // The car drives off: the view waits the delay, as after the mouse, then comes back behind.
    p.parked = false;
    run(60);
    CHECK(s.yaw == kept);
    run(600);
    CHECK(s.yaw == 0.0f);
    // Delay that ran before the press does not count after it.
    turn();
    p.parked = false;
    for (int i = 0; i < 108; ++i) tick(false, true, false, 0.0f);
    run(300, true);
    run(60);
    CHECK(s.yaw == left);
    // A tap while the view already swings back, the controller long in use: nothing is kept, and it reaches the back.
    turn();
    p.parked = false;
    run(30);
    CHECK(s.yaw != 0.0f && s.yaw < left);
    run(5, true);
    p.parked = true;
    run(600);
    CHECK(!k.kept);
    CHECK(s.yaw == 0.0f);
    // The pad's right stick takes the view: the mouse's angle swings away at once, parked or not.
    turn();
    run(1, true);
    run(30);
    CHECK(s.yaw == left);
    auto stick = [&](int ticks, bool held) {
        for (int i = 0; i < ticks; ++i) tick(held, false, true, 0.0f);
    };
    stick(30, false);
    run(600);
    CHECK(s.yaw == 0.0f);
    // Look Back again and again on a kept angle, the stick each time on its way down before it is read: parked, and driving.
    for (const bool parked : {true, false}) {
        turn();
        p.parked = parked;
        for (int press = 0; press < 3; ++press) {
            stick(8, false);
            stick(60, true);
            stick(5, false);
            run(30);
            CHECK(k.kept);
            CHECK(s.yaw == left);
        }
    }
    // Still out to the side after the release: it takes the view.
    turn();
    stick(8, false);
    stick(60, true);
    stick(60, false);
    CHECK(!k.kept);
    run(600);
    CHECK(s.yaw == 0.0f);
    // Look Back with the stick pulled down: it travels for a while before Look Back is read, and springs back through the dead zone
    // after it. Neither counts as moving the stick.
    turn();
    for (int i = 0; i < 8; ++i) tick(false, false, true, 0.0f);
    for (int i = 0; i < 60; ++i) tick(true, false, true, 0.0f);
    for (int i = 0; i < 5; ++i) tick(false, false, true, 0.0f);
    CHECK(k.kept);
    const float after = s.yaw;
    CHECK(after == left);
    run(600);
    CHECK(s.yaw == after);
    // Anything besides the device takes the view, during the hold or after it: mouse look off, a cutscene, a menu.
    for (const bool during : {true, false}) {
        turn();
        run(30, true);
        run(1, during, false);
        CHECK(!k.kept);
        run(600);
        CHECK(s.yaw == 0.0f);
    }
    // The key, with the mouse in use: the step is the usual one, and nothing is left over.
    turn();
    tick(true, true, false, 0.0f);
    tick(false, true, false, 0.0f);
    CHECK(s.yaw == left);
    CHECK(!k.kept);
}

// Which of the gate's reasons is the device alone, and the right stick of every pad record.
void TestDeviceAloneAndSticks() {
    Facts f;
    f.wanted = f.focused = f.driving = true;
    CHECK(OnlyTheDeviceIsAway(f));
    for (bool Facts::* gate : {&Facts::wanted, &Facts::focused}) {
        Facts g = f;
        g.*gate = false;
        CHECK(!OnlyTheDeviceIsAway(g));
    }
    for (bool Facts::* gate : {&Facts::menu, &Facts::phone, &Facts::map, &Facts::overlay, &Facts::cutscene}) {
        Facts g = f;
        g.*gate = true;
        CHECK(!OnlyTheDeviceIsAway(g));
    }
    f.keyboard_mouse = true;
    CHECK(!OnlyTheDeviceIsAway(f));
    uint8_t records[256];
    std::memset(records, 128, sizeof(records));
    CHECK(!larecomp::camorbit::AnyPadRightStick(records));
    for (int byte : {18, 19, 64 + 18, 128 + 19, 192 + 18}) {
        records[byte] = 255;
        CHECK(larecomp::camorbit::AnyPadRightStick(records));
        records[byte] = 128;
    }
    records[16] = records[17] = 255;  // the left stick
    CHECK(!larecomp::camorbit::AnyPadRightStick(records));
}

void TestOrbitTurnUnits() {
    CHECK(std::fabs(OrbitTurnUnits(3.14159265f, -180.0f, 180.0f) - 180.0f) < 0.001f);
    CHECK(std::fabs(OrbitTurnUnits(-0.68f, -3.14159265f, 3.14159265f) + 0.68f) < 0.0001f);
    CHECK(OrbitTurnUnits(1.0f, 0.0f, 0.0f) == 0.0f);
    CHECK(OrbitTurnUnits(1.0f, 5.0f, -5.0f) == 0.0f);
}

void TestTakeOverAndDevice() {
    LookParams p = Chase();
    LookState s;
    Turn(s, p, 2.5f, 0.0f);
    Still(s, p, 1.5f + 0.7f);
    CHECK(s.swinging);
    const float mid = s.yaw;
    StepLook(s, true, 10.0f, 0.0f, 1.0f / 60.0f, p);  // the hand takes over from where the view is
    CHECK(!s.swinging && Near(s.yaw, mid + 0.035f, 1e-5));
    const float taken = s.yaw;
    Still(s, p, 1.45f);
    CHECK(s.yaw == taken);
    Still(s, p, 0.1f);
    CHECK(s.yaw < taken && s.yaw > taken - 0.02f);  // and starts gently again
    // A controller takes over: the same gentle swing, with no delay and also while parked, and nothing left at the end.
    p.parked = true;
    LookState d;
    Turn(d, p, 2.0f, 0.2f);
    StepLook(d, false, 500.0f, 500.0f, 1.0f / 60.0f, p);
    CHECK(d.yaw < 2.0f && d.yaw > 1.98f);
    Still(d, p, 3.0f, 1.0f / 60.0f, false);
    CHECK(d.yaw == 0.0f && d.pitch == 0.0f);
    // A delay of 0 (the row's OFF) starts the swing at once.
    LookParams now = Chase();
    now.return_delay = 0.0f;
    LookState z;
    Turn(z, now, 1.0f, 0.0f);
    Still(z, now, 0.2f);
    CHECK(z.yaw < 1.0f);
}

void TestPauseWhileParked() {
    LookParams p = Chase();
    p.parked = true;
    p.keep = true;  // the keyboard and mouse, no cutscene
    LookState s;
    Turn(s, p, 3.1f, 0.2f);
    const float yaw = s.yaw, pitch = s.pitch;
    Still(s, p, 10.0f, 1.0f / 60.0f, false);  // the pause menu
    CHECK(s.yaw == yaw && s.pitch == pitch);
    Still(s, p, 0.15f, 1.0f / 60.0f, false);  // the gate's wait to engage again
    Still(s, p, 5.0f);
    CHECK(s.yaw == yaw && s.pitch == pitch);
    p.keep = false;  // a controller takes over, mouse look off, a cutscene
    Still(s, p, 3.0f, 1.0f / 60.0f, false);
    CHECK(s.yaw == 0.0f && s.pitch == 0.0f);
    // Driving: a menu swings it back, as before.
    p.keep = true;
    p.parked = false;
    Turn(s, p, 2.0f, 0.0f);
    Still(s, p, 3.0f, 1.0f / 60.0f, false);
    CHECK(s.yaw == 0.0f);
    // Put straight from outside during a swing: it stays straight.
    Turn(s, p, 2.0f, 0.0f);
    Still(s, p, 2.0f);
    CHECK(s.swinging);
    s.yaw = s.pitch = 0.0f;
    Still(s, p, 0.1f);
    CHECK(s.yaw == 0.0f && !s.swinging);
}

void TestCarJump() {
    CarMotion m;
    CHECK(!m.Sample(0.0, 1, 0.0f, 0.0f, 0.0f));
    CHECK(!m.Sample(0.2, 1, 10.0f, 0.0f, 0.0f) && !m.parked);  // 180 km/h is driving
    CHECK(m.Sample(0.4, 1, 500.0f, 0.0f, 0.0f) && m.parked);
    CHECK(!m.Sample(5.0, 1, 500.5f, 0.0f, 0.0f));  // a pause
    CHECK(m.Sample(9.0, 1, 900.0f, 0.0f, 0.0f));   // somewhere else after a load
}

// Other camera views report the same car half a metre higher: that must not read as driving or as a jump, while a real drive off and
// a car put somewhere else are still seen.
void TestCarTwoCameras() {
    for (float fps : {30.0f, 144.0f}) {
        CarMotion m;
        double t = 0.0;
        float x = 0.0f;
        int frame = 0, jumps = 0;
        // Camera 1 reports, camera 2 (0.5 m higher) every `every` frames besides; `first` can fall silent.
        const auto run = [&](float seconds, float speed, int every, bool first) {
            for (int i = 0; i < int(seconds * fps); ++i, ++frame) {
                t += 1.0 / fps;
                x += speed / fps;
                if (first) jumps += m.Sample(t, 1, x, 0.0f, 0.0f);
                if (every && frame % every == 0) jumps += m.Sample(t, 2, x, 0.5f, 0.0f);
            }
        };
        run(5.0f, 0.0f, 3, true);
        CHECK(m.parked && jumps == 0);
        run(0.2f, 0.0f, 1, false);  // the first quiet for under a quarter second, then back
        CHECK(m.parked && jumps == 0);
        run(1.0f, 0.0f, 3, true);
        CHECK(m.parked && jumps == 0 && m.from == 1u);
        run(2.0f, 0.0f, 1, false);  // a look back held: the other is followed
        CHECK(m.parked && jumps == 0 && m.from == 2u);
        run(2.0f, 0.0f, 3, true);  // and it keeps being followed while it reports
        CHECK(m.parked && jumps == 0);
        run(1.0f, 0.0f, 0, true);  // until it is quiet
        CHECK(m.parked && jumps == 0 && m.from == 1u);
        run(1.0f, 20.0f, 3, true);  // a real drive off
        CHECK(!m.parked && jumps == 0);
        run(1.0f, 0.0f, 3, true);
        CHECK(m.parked);
        x += 800.0f;  // put somewhere else while both report
        run(0.5f, 0.0f, 3, true);
        CHECK(jumps == 1 && m.parked);
    }
}

// At speed, a change of camera view or a hitch is not a jump, however far the car went in the meantime.
void TestCarFast() {
    for (float fps : {30.0f, 144.0f}) {
        for (float kmh : {60.0f, 200.0f, 320.0f}) {
            CarMotion m;
            const float v = kmh / 3.6f;
            double t = 0.0;
            int jumps = 0;
            const auto run = [&](float seconds, uint32_t camera) {
                for (int i = 0; i < int(seconds * fps); ++i) {
                    t += 1.0 / fps;
                    jumps += m.Sample(t, camera, v * float(t), camera == 2 ? 0.5f : 0.0f, 0.0f);
                }
            };
            run(2.0f, 1);
            CHECK(!m.parked);
            run(1.0f, 2);  // another view, or Look Back held
            CHECK(!m.parked && m.from == 2u);
            run(1.0f, 1);
            CHECK(!m.parked && m.from == 1u && jumps == 0);
            t += 0.8;  // a hitch
            jumps += m.Sample(t, 1, v * float(t), 0.0f, 0.0f);
            CHECK(!m.parked && jumps == 0);
        }
    }
    CarMotion load;
    for (int i = 0; i < 60; ++i) load.Sample(i / 60.0, 1, 0.0f, 0.0f, 0.0f);
    CHECK(load.parked && load.Sample(5.0, 1, 800.0f, 0.0f, 0.0f) && load.parked);
    CarMotion respawn;
    for (int i = 0; i < 60; ++i) respawn.Sample(i / 60.0, 1, 0.0f, 0.0f, 0.0f);
    CHECK(respawn.Sample(2.0, 1, 30.0f, 0.0f, 0.0f) && respawn.parked);
}

void TestCarMotion() {
    for (float fps : {30.0f, 60.0f, 144.0f}) {
        CarMotion m;
        CHECK(m.parked);
        double t = 0.0;
        float x = 0.0f;
        const auto drive = [&](float kmh, float seconds) {
            for (int i = 0; i < int(seconds * fps); ++i) {
                t += 1.0 / fps;
                x += kmh / 3.6f / fps;
                m.Sample(t, 1, x, 5.0f, 0.0f);
            }
        };
        drive(0.0f, 1.0f);
        CHECK(m.parked);
        drive(5.0f, 1.0f);
        CHECK(m.parked);  // between the two thresholds it stays as it was
        drive(30.0f, 0.5f);
        CHECK(!m.parked);
        drive(5.0f, 1.0f);
        CHECK(!m.parked);
        drive(3.0f, 0.5f);
        CHECK(m.parked);
    }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The gate
// ---------------------------------------------------------------------------------------------------------------------------------
Facts Road() {
    Facts f;
    f.wanted = true;
    f.keyboard_mouse = true;
    f.focused = true;
    f.driving = true;
    return f;
}

void TestDecide() {
    CHECK(Decide(Road()) == Why::On);

    Facts f = Road();
    f.wanted = false;
    CHECK(Decide(f) == Why::Off);
    f = Road(); f.keyboard_mouse = false;
    CHECK(Decide(f) == Why::PadInUse);
    f = Road(); f.focused = false;
    CHECK(Decide(f) == Why::NoFocus);
    f = Road(); f.menu = true;
    CHECK(Decide(f) == Why::Menu);
    f = Road(); f.overlay = true;
    CHECK(Decide(f) == Why::Overlay);
    f = Road(); f.map = true;
    CHECK(Decide(f) == Why::Map);
    f = Road(); f.phone = true;
    CHECK(Decide(f) == Why::Phone);
    f = Road(); f.cutscene = true;
    CHECK(Decide(f) == Why::Cutscene);
    f = Road(); f.cutscene = true; f.driving = false; f.menu = true;
    CHECK(Decide(f) == Why::Cutscene);  // its own reason, ahead of the soft release and menus
    f = Road(); f.driving = false;
    CHECK(Decide(f) == Why::NotDriving);

    // Every one of those is a "no": exactly the all-clear is a yes (a table over the nine booleans).
    int yes = 0;
    for (int bits = 0; bits < 512; ++bits) {
        Facts g;
        g.wanted = bits & 1;
        g.keyboard_mouse = bits & 2;
        g.focused = bits & 4;
        g.driving = bits & 8;
        g.menu = bits & 16;
        g.phone = bits & 32;
        g.map = bits & 64;
        g.overlay = bits & 128;
        g.cutscene = bits & 256;
        const bool want = g.wanted && g.keyboard_mouse && g.focused && g.driving && !g.menu && !g.phone && !g.map && !g.overlay && !g.cutscene;
        CHECK((Decide(g) == Why::On) == want);
        yes += want ? 1 : 0;
    }
    CHECK(yes == 1);

    // The first reason wins and is a hard one when there is one: a menu over a car that is not driven is a menu, a controller in use with the window out of focus is the focus.
    f = Road(); f.driving = false; f.menu = true;
    CHECK(Decide(f) == Why::Menu);
    f = Road(); f.focused = false; f.keyboard_mouse = false;
    CHECK(Decide(f) == Why::NoFocus);
    CHECK(WhyText(Why::PadInUse) != nullptr && WhyText(Why::On) != nullptr);
}

void TestGate() {
    Gate g;
    int64_t t = 5000;
    Facts road = Road();

    // Taking hold needs everything to say yes for 150 ms, so a menu that closes does not make the pointer jump the first frame.
    CHECK(!g.Step(road, t));
    CHECK(!g.Step(road, t + 100));
    CHECK(g.Step(road, t + 150));
    CHECK(g.on());
    t += 150;

    // A hard "no" lets go at once, every kind of it.
    for (int kind = 0; kind < 7; ++kind) {
        Gate h;
        int64_t u = 100;
        h.Step(road, u);
        CHECK(h.Step(road, u + 150));
        Facts f = road;
        if (kind == 0) f.keyboard_mouse = false;  // a controller took over
        if (kind == 1) f.focused = false;         // focus lost
        if (kind == 2) f.menu = true;             // a menu opened
        if (kind == 3) f.overlay = true;          // an overlay
        if (kind == 4) f.wanted = false;          // the setting was turned off
        if (kind == 5) f.map = true;              // the map took the pointer
        if (kind == 6) f.cutscene = true;         // a cutscene started
        CHECK(!h.Step(f, u + 151));
        CHECK(!h.on());
        // ... and when the reason is gone it takes 150 ms again, not at once.
        CHECK(!h.Step(road, u + 152));
        CHECK(!h.Step(road, u + 250));
        CHECK(h.Step(road, u + 302));
    }
    {
        Gate h;
        h.Step(road, 0);
        h.Step(road, 200);
        Facts f = road;
        f.phone = true;
        CHECK(!h.Step(f, 201));  // the phone is a hard one too
    }
    {
        // A cutscene is its own hard reason: it releases at once even when the HUD has also
        // stopped (NotDriving would otherwise hold the pointer for 500 ms), and driving resumes normally after it.
        Gate h;
        h.Step(road, 0);
        CHECK(h.Step(road, 160));
        Facts cut = road;
        cut.cutscene = true;
        cut.driving = false;
        CHECK(!h.Step(cut, 161));
        CHECK(!h.on() && h.why() == Why::Cutscene);
        CHECK(!h.Step(cut, 400));  // no grace while the scene stays up
        CHECK(!h.Step(road, 401)); // the usual 150 ms engage delay after it ends
        CHECK(h.Step(road, 551));
        CHECK(h.why() == Why::On);
    }

    // A soft "no" (the HUD skipped a beat) is ridden out for 500 ms; a longer one lets go.
    Gate soft;
    soft.Step(road, 0);
    CHECK(soft.Step(road, 160));
    Facts nd = road;
    nd.driving = false;
    CHECK(soft.Step(nd, 200));
    CHECK(soft.Step(nd, 500));
    CHECK(soft.Step(nd, 699));
    CHECK(!soft.Step(nd, 701));  // 500 ms since the first soft no at 200
    CHECK(!soft.Step(nd, 750));
    // ... but a soft no that ends in time costs nothing, and the next one starts a new count.
    Gate blink;
    blink.Step(road, 0);
    CHECK(blink.Step(road, 160));
    CHECK(blink.Step(nd, 200));
    CHECK(blink.Step(nd, 600));
    CHECK(blink.Step(road, 650));
    CHECK(blink.Step(nd, 700));
    CHECK(blink.Step(nd, 1100));   // 400 ms into the new count
    CHECK(!blink.Step(nd, 1201));  // 501 ms

    // A soft no does not get a gate that was never on to take hold, and a hard one during it wins at once.
    Gate off;
    CHECK(!off.Step(nd, 0));
    CHECK(!off.Step(nd, 1000));
    Gate mixed;
    mixed.Step(road, 0);
    CHECK(mixed.Step(road, 200));
    CHECK(mixed.Step(nd, 300));
    Facts hard = nd;
    hard.menu = true;
    CHECK(!mixed.Step(hard, 310));

    // The engage delay starts over when the "yes" is interrupted.
    Gate flick;
    flick.Step(road, 0);
    flick.Step(road, 100);
    Facts menu = road;
    menu.menu = true;
    flick.Step(menu, 120);
    CHECK(!flick.Step(road, 130));
    CHECK(!flick.Step(road, 250));  // only 120 ms since the new start at 130
    CHECK(flick.Step(road, 281));
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The steering ramp
// ---------------------------------------------------------------------------------------------------------------------------------
// Runs the ramp for `seconds` at a frame time and returns the value.
float Run(float value, int dir, float seconds, float dt, const SteerParams& p) {
    int steps = int(std::lround(seconds / dt));
    for (int i = 0; i < steps; ++i) value = StepSteer(value, dir, dt, p);
    return value;
}

void TestMenuDrag() {
    // The gate: a drag off the road turns relative mode on at once, without a look being wanted, a car or the engage delay.
    Facts menu;
    menu.keyboard_mouse = true;
    menu.focused = true;
    menu.menu = true;
    CHECK(Decide(menu) == Why::Off);
    menu.drag = true;
    CHECK(Decide(menu) == Why::Drag);
    Gate g;
    CHECK(g.Step(menu, 1000));                    // the same frame, no 150 ms wait
    Facts let_go = menu;
    let_go.drag = false;
    let_go.wanted = true;
    CHECK(!g.Step(let_go, 1016));                 // released: back to "a menu is up", off at once
    CHECK(g.Step(menu, 1032));
    let_go.menu = false;                          // the garage car view has no menu movie
    CHECK(!g.Step(let_go, 1048));                 // release the pointer without the road's grace period
    // The hard reasons still win.
    {
        Facts cut = let_go;
        cut.drag = true;
        cut.cutscene = true;
        CHECK(Decide(cut) == Why::Cutscene);
    }
    for (int i = 0; i < 5; ++i) {
        Facts f = menu;
        if (i == 0) f.overlay = true;
        if (i == 1) f.focused = false;
        if (i == 2) f.keyboard_mouse = false;
        if (i == 3) f.map = true;
        if (i == 4) f.phone = true;
        CHECK(Decide(f) != Why::Drag && Decide(f) != Why::On);
    }
    CHECK(WhyText(Why::Drag) != nullptr);

    // The stick: still = centred; any motion clears the dead zones; fast = full lock; up on the desk = up on the stick; let go = centred at once.
    DragParams p;
    const float dt = 1.0f / 60.0f;
    DragStick s;
    for (int i = 0; i < 30; ++i) StepDrag(s, true, 0.0f, 0.0f, dt, p);
    CHECK(s.x == 0.0f && s.y == 0.0f);
    for (int i = 0; i < 30; ++i) StepDrag(s, true, 1.0f, 0.0f, dt, p);   // 60 counts/s, a crawl
    CHECK(s.x > 0.55f && s.x < 0.62f && s.y == 0.0f);
    // ... and it is enough for the garage: 0.3 dead zone rescaled (sub_8260C5C8), then more than 0.1 of that (sub_82251FD0).
    CHECK((s.x - 0.3f) / 0.7f > 0.1f);
    for (int i = 0; i < 30; ++i) StepDrag(s, true, -100.0f, 0.0f, dt, p);  // 6000 counts/s
    CHECK(Near(s.x, -1.0, 1e-3));
    for (int i = 0; i < 30; ++i) StepDrag(s, true, 0.0f, -10.0f, dt, p);   // the mouse pushed away = up
    CHECK(s.y > 0.5f && s.x == 0.0f);
    StepDrag(s, false, 50.0f, 50.0f, dt, p);
    CHECK(s.x == 0.0f && s.y == 0.0f);
    // The same drag reads the same at any frame rate.
    for (float fdt : {1.0f / 30.0f, 1.0f / 144.0f}) {
        DragStick t;
        for (int i = 0; i < int(1.0f / fdt); ++i) StepDrag(t, true, 600.0f * fdt, 0.0f, fdt, p);  // 600 counts/s
        CHECK(Near(t.x, 0.55 + 0.45 * 600.0 / 900.0, 0.02));
    }
    // A 125 Hz mouse at 240 fps: motion in about every other frame. The gaps do not pull the stick back under the garage's threshold.
    {
        const float fdt = 1.0f / 240.0f;
        DragStick t;
        float lowest = 1.0f;
        for (int i = 0; i < 240; ++i) {
            StepDrag(t, true, (i % 2 == 0) ? 1.0f : 0.0f, 0.0f, fdt, p);  // 120 counts/s, a slow drag
            if (i > 60) lowest = std::min(lowest, t.x);
        }
        CHECK((lowest - 0.3f) / 0.7f > 0.1f);
        // Stopping: centred within a tenth of a second.
        for (int i = 0; i < 24; ++i) StepDrag(t, true, 0.0f, 0.0f, fdt, p);
        CHECK(t.x == 0.0f);
    }
    DragParams inv = p;
    inv.invert_x = true;
    inv.invert_y = true;
    DragStick u;
    for (int i = 0; i < 30; ++i) StepDrag(u, true, 10.0f, 10.0f, dt, inv);
    CHECK(u.x < 0.0f && u.y > 0.0f);
}

// Photo mode and the garage's car view: the counts applied add up to the counts moved, at any speed and frame rate, and then stop.
void TestDragTurn() {
    for (float fps : {30.0f, 60.0f, 120.0f, 144.0f, 240.0f}) {
        const float dt = 1.0f / fps;
        for (float seconds : {0.05f, 1.0f, 3.0f}) {  // a fast flick and two slower drags of the same distance
            DragTurn s;
            const int frames = std::max(1, int(seconds * fps));
            float sum_x = 0.0f, sum_y = 0.0f, x = 0.0f, y = 0.0f;
            for (int i = 0; i < frames; ++i) {
                StepDragTurn(s, 600.0f / frames, -300.0f / frames, dt, x, y);
                CHECK(x >= 0.0f && y <= 0.0f);
                sum_x += x;
                sum_y += y;
            }
            // The hand has stopped: everything is in within a fifth of a second, and after it nothing moves.
            for (int i = 0; i < int(0.2f * fps) + 1; ++i) {
                StepDragTurn(s, 0.0f, 0.0f, dt, x, y);
                sum_x += x;
                sum_y += y;
            }
            CHECK(Near(sum_x, 600.0, 0.01) && Near(sum_y, -300.0, 0.01));
            StepDragTurn(s, 0.0f, 0.0f, dt, x, y);
            CHECK(x == 0.0f && y == 0.0f);
        }
    }
    // The slightest motion turns by exactly that much: no jump.
    DragTurn s;
    float x = 0.0f, y = 0.0f;
    StepDragTurn(s, 1.0f, 0.0f, 1.0f / 60.0f, x, y);
    CHECK(x > 0.0f && x <= 1.0f);
    // Photo mode: the game's own step (dead zone off, times rate, times the frame's time) gives back the turn asked for, however large.
    for (float fps : {30.0f, 60.0f, 120.0f}) {
        for (float turn : {0.0035f, -0.05f, 1.4f}) {
            const float v = PhotoStickValue(turn, 2.0f, 1.0f / fps);
            const float taken = std::fabs(v) > 0.3f ? (std::fabs(v) - 0.3f) / 0.7f : 0.0f;
            CHECK(Near((v < 0.0f ? -taken : taken) * 2.0f / fps, turn, 1e-6));
        }
    }
    CHECK(PhotoStickValue(0.0f, 2.0f, 0.016f) == 0.0f && PhotoStickValue(1.0f, 2.0f, 0.0f) == 0.0f);
    // A big turn is taken in steps no bigger than the stick's own, which add up to it; a small one in one.
    for (float yaw : {0.0f, 0.0035f, -0.7f, 4.2f}) {
        for (float pitch : {0.0f, -0.003f, 0.42f, -2.1f}) {
            const PhotoSteps s = SplitPhotoTurn(yaw, pitch);
            CHECK(s.count >= 1 && s.count <= kPhotoMaxSteps);
            CHECK(std::fabs(s.yaw) <= kPhotoStepYaw * 1.0001f && std::fabs(s.pitch) <= kPhotoStepPitch * 1.0001f);
            CHECK(Near(s.yaw * s.count, yaw, 1e-4) && Near(s.pitch * s.count, pitch, 1e-4));
        }
    }
    CHECK(SplitPhotoTurn(0.02f, 0.02f).count == 1);
    CHECK(SplitPhotoTurn(0.0f, 100.0f).count == kPhotoMaxSteps && SplitPhotoTurn(0.0f, 100.0f).pitch <= kPhotoStepPitch * 1.0001f);
    // Zoom: the view turns slower in the proportion the picture is magnified.
    CHECK(Near(DragZoomScale(25.0f, 25.0f), 1.0, 1e-6));
    CHECK(Near(DragZoomScale(10.0f, 25.0f), std::tan(5.0 * 3.14159265 / 180.0) / std::tan(12.5 * 3.14159265 / 180.0), 1e-5));
    CHECK(DragZoomScale(0.0f, 25.0f) == 1.0f && DragZoomScale(25.0f, 0.0f) == 1.0f);
}

void TestSteerRamp() {
    SteerParams p;
    CHECK(Near(p.rise_s, 0.20, 1e-6) && Near(p.return_s, 0.25, 1e-6));
    p.rise_s = 0.40f;  // Exercise a user-selected rise as well as the default.

    // A selected 0.4 s rise reaches half lock in 0.2 s at common frame rates.
    for (float dt : {1.0f / 30.0f, 1.0f / 60.0f, 1.0f / 144.0f, 1.0f / 240.0f}) {
        CHECK(Near(Run(0.0f, +1, 0.2f, dt, p), 0.5, 0.02));
        CHECK(Near(Run(0.0f, -1, 0.2f, dt, p), -0.5, 0.02));
        CHECK(Near(Run(0.0f, +1, 0.1f, dt, p), 0.25, 0.02));
        CHECK(Near(Run(0.0f, +1, 0.4f, dt, p), 1.0, 0.02));
        CHECK(Run(0.0f, +1, 2.0f, dt, p) == 1.0f);   // never past full lock
        CHECK(Run(0.0f, -1, 2.0f, dt, p) == -1.0f);
        // Let go at full lock: back to centre in 0.25 s, and it stays there.
        // 0.125 s is not a whole number of frames at 30 and 60 FPS: Run steps lround(0.125 / dt) frames, so the expected
        // value is the linear return over the frames actually run (0.5 at 144 and 240 FPS).
        CHECK(Near(Run(1.0f, 0, 0.125f, dt, p), 1.0 - double(std::lround(0.125 / dt)) * dt / p.return_s, 0.02));
        CHECK(Run(1.0f, 0, 0.3f, dt, p) == 0.0f);
        CHECK(Run(-1.0f, 0, 0.3f, dt, p) == 0.0f);
        CHECK(Run(0.0f, 0, 1.0f, dt, p) == 0.0f);    // at rest it stays at rest
    }

    // The ramp's own numbers, exactly: one step is dt / rise_s.
    CHECK(Near(StepSteer(0.0f, +1, 0.04f, p), 0.1, 1e-6));
    CHECK(Near(StepSteer(0.5f, 0, 0.025f, p), 0.4, 1e-6));  // 1 / 0.25 s = 4 per second

    // A tap is a small correction: 50 ms of key is 12.5 % of lock and then it comes back; it never reaches the end.
    float v = Run(0.0f, +1, 0.05f, 1.0f / 240.0f, p);
    CHECK(Near(v, 0.125, 0.01));
    CHECK(Run(v, 0, 0.1f, 1.0f / 240.0f, p) < 0.01f);

    // Opposite steering passes through centre immediately, then builds from there.
    CHECK(Near(StepSteer(1.0f, -1, 0.04f, p), -0.1, 1e-6));
    CHECK(Near(StepSteer(-1.0f, +1, 0.04f, p), 0.1, 1e-6));
    CHECK(Near(Run(1.0f, -1, 0.2f, 1.0f / 240.0f, p), -0.5, 0.02));
    CHECK(Run(1.0f, -1, 0.4f, 1.0f / 240.0f, p) == -1.0f);

    // A stall must not become a jump: dt is clamped to 0.1 s.
    CHECK(Near(StepSteer(0.0f, +1, 5.0f, p), 0.25, 1e-6));
    CHECK(StepSteer(0.3f, +1, -1.0f, p) == 0.3f);  // no negative time

    // The times are tunable, and a silly one cannot divide by zero.
    SteerParams quick;
    quick.rise_s = 0.05f;
    quick.return_s = 0.05f;
    CHECK(Near(Run(0.0f, +1, 0.05f, 1.0f / 240.0f, quick), 1.0, 0.03));
    SteerParams zero;
    zero.rise_s = 0.0f;
    zero.return_s = 0.0f;
    const float z = StepSteer(0.0f, +1, 0.1f, zero);
    CHECK(std::isfinite(z) && z >= 0.0f && z <= 1.0f);
    CHECK(StepSteer(0.0f, +1, 1.0f / 240.0f, zero) == 1.0f);
    CHECK(StepSteer(1.0f, -1, 1.0f / 240.0f, zero) == -1.0f);

    // At the game's speed there is no ramp of ours: full lock, the other full lock and centre, each in one step.
    SteerParams game;
    game.game_speed = true;
    CHECK(StepSteer(0.0f, +1, 0.001f, game) == 1.0f);
    CHECK(StepSteer(1.0f, -1, 0.001f, game) == -1.0f);
    CHECK(StepSteer(1.0f, 0, 0.001f, game) == 0.0f);
    CHECK(StepSteer(-1.0f, 0, 0.0f, game) == 0.0f);

    // At every frame rate the value is the same function of time (a game at 30 FPS steers like one at 240).
    const float at240 = Run(0.0f, +1, 0.3f, 1.0f / 240.0f, p);
    const float at60 = Run(0.0f, +1, 0.3f, 1.0f / 60.0f, p);
    const float at30 = Run(0.0f, +1, 0.3f, 1.0f / 30.0f, p);
    CHECK(Near(at240, at60, 0.02) && Near(at60, at30, 0.02));

    // It is monotonic while a key is held and while it returns.
    float last = 0.0f;
    bool monotonic = true;
    for (int i = 0; i < 200; ++i) {
        const float next = StepSteer(last, +1, 1.0f / 240.0f, p);
        monotonic = monotonic && next >= last;
        last = next;
    }
    CHECK(monotonic);
    for (int i = 0; i < 200; ++i) {
        const float next = StepSteer(last, 0, 1.0f / 240.0f, p);
        monotonic = monotonic && next <= last;
        last = next;
    }
    CHECK(monotonic && last == 0.0f);
}

void TestSteerAxis() {
    CHECK(SteerToAxis(0.0f) == 0);
    CHECK(SteerToAxis(1.0f) == 32767);
    CHECK(SteerToAxis(-1.0f) == -32767);
    CHECK(SteerToAxis(0.5f) == 16384 || SteerToAxis(0.5f) == 16383);
    CHECK(SteerToAxis(5.0f) == 32767 && SteerToAxis(-5.0f) == -32767);  // clamped

    // A short keyboard correction must clear the game's steering dead zone;
    // the normal stick converter stays linear for camera drag.
    SteerParams params;
    const float one_poll = StepSteer(0.0f, 1, 1.0f / 240.0f, params);
    CHECK(KeyboardSteerToAxis(0.0f) == 0);
    CHECK(KeyboardSteerToAxis(one_poll) > 6554);
    CHECK(KeyboardSteerToAxis(-one_poll) < -6554);
    for (float ramp : {0.01f, 0.05f, 0.15f, 0.3f, 0.5f, 0.8f, 1.0f}) {
        const float stick = KeyboardSteerToAxis(ramp) / 32767.0f;
        const float predicted = std::pow(std::max((stick - 0.19f) / 0.81f, 0.0f), 3.0f);
        CHECK(Near(predicted, ramp, 0.0002));
        CHECK(KeyboardSteerToAxis(-ramp) == -KeyboardSteerToAxis(ramp));
    }
    CHECK(KeyboardSteerToAxis(1.0f) == 32767);
    CHECK(KeyboardSteerToAxis(-1.0f) == -32767);
    CHECK(KeyboardSteerToAxis(5.0f) == 32767 && KeyboardSteerToAxis(-5.0f) == -32767);

    auto step = StepKeyboardSteer(0.5f, 0, 0.01f, params, false);
    CHECK(step.value == 0.0f && step.axis == 0);  // focus loss or an overlay clears immediately
    step = StepKeyboardSteer(0.0f, 1, 0.1f, params, true);
    CHECK(Near(step.value, 0.5, 1e-6));
    CHECK(step.axis == KeyboardSteerToAxis(step.value));

    // Key and stick on one axis: the larger magnitude wins, a tie is the stick's.
    CHECK(MergeAxis(0, 16000) == 16000);
    CHECK(MergeAxis(0, -16000) == -16000);
    CHECK(MergeAxis(20000, 16000) == 20000);
    CHECK(MergeAxis(-20000, 16000) == -20000);
    CHECK(MergeAxis(-20000, -32767) == -32767);
    CHECK(MergeAxis(15000, 15000) == 15000);
    CHECK(MergeAxis(-15000, 15000) == -15000);
    CHECK(MergeAxis(-32768, 100) == -32768);  // the int16 minimum has no overflow in the comparison
    CHECK(MergeAxis(0, 0) == 0);
}

void TestSteerGateBehavior() {
    SteerGate gate;
    SteerParams p;
    bool browser = false, ui = false;
    const auto browser_input = [&] { return browser; };
    const auto ui_input = [&] { return ui; };
    const auto capture = [&] { return KeyboardOverlayCapturesInput(browser_input, ui_input); };
    const auto feed = [&] {
        const bool overlay = KeyboardOverlayCapturesInput(browser_input, ui_input);
        gate.Advance(1, .1f, p, false, overlay);
    };
    CHECK(!capture());
    feed(); CHECK(gate.Axis(capture()) > 0);
    browser = true;
    CHECK(capture()); feed(); CHECK(gate.Axis(false) == 0);
    browser = false; ui = true;
    CHECK(capture()); feed(); CHECK(gate.Axis(false) == 0);
    browser = true; CHECK(capture());
    browser = false; ui = false;
    CHECK(gate.Enabled(false, false));
    CHECK(gate.Advance(1, .1f, p, false, false).axis > 0);
    CHECK(gate.Axis(false) > 0);
    gate.Focus(false);
    CHECK(!gate.Focused() && gate.Axis(false) == 0);
    CHECK(gate.Advance(1, .1f, p, false, false).axis == 0);
    gate.Focus(true);
    CHECK(gate.Advance(1, .01f, p, false, false).value < .06f);
    CHECK(gate.Axis(false) > 0);  // the new epoch must be published with the axis
    CHECK(gate.Axis(true) == 0);
    browser = true; CHECK(gate.Axis(capture()) == 0);
    browser = false; ui = true; CHECK(gate.Axis(capture()) == 0);
    ui = false;
    CHECK(gate.Advance(1, .1f, p, false, true).axis == 0);
    CHECK(gate.Advance(1, .1f, p, true, false).axis == 0);
    // At the game's speed the gate hands over the whole axis on the first step and takes it back on the first step without a key.
    SteerParams game;
    game.game_speed = true;
    CHECK(gate.Advance(1, .001f, game, false, false).axis == 32767);
    CHECK(gate.Advance(-1, .001f, game, false, false).axis == -32767);
    CHECK(gate.Advance(0, .001f, game, false, false).axis == 0);
    CHECK(gate.Advance(1, .001f, game, true, false).axis == 0);
    CHECK(gate.Advance(1, .001f, game, false, true).axis == 0);
    CHECK(gate.Advance(1, .1f, p, false, false).axis > 0);
    gate.Focus(false);
    gate.Focus(true);  // focus can return between polls
    CHECK(gate.Advance(1, .01f, p, false, false).value < .06f);
    CHECK(gate.Axis(false) > 0);

    // A poll started before focus loss must not publish into the new epoch.
    gate.AdvanceWith(1, .1f, p, false, false, [&] { gate.Focus(false); gate.Focus(true); });
    CHECK(gate.Axis(false) == 0);
    CHECK(gate.Advance(1, .01f, p, false, false).axis > 0);
    CHECK(gate.Axis(false) > 0);
}

void TestSteerSettingDefault() {
    std::string here = __FILE__;
    const auto slash = here.find_last_of("/\\");
    here = slash == std::string::npos ? "" : here.substr(0, slash + 1);
    std::ifstream setting(here + "../../settings/generated/settings_input_keyboard_driving.h");
    std::stringstream contents;
    contents << setting.rdbuf();
    const auto row = contents.str();
    const std::string prefix = "REX_SETTING(f64, kb_steer_rise, ";
    const auto pos = row.find(prefix);
    CHECK(bool(setting) && pos != std::string::npos);
    if (pos != std::string::npos) CHECK(Near(std::stod(row.substr(pos + prefix.size())), SteerParams{}.rise_s, 1e-6));
    CHECK(row.find("REX_SETTING(bool, kb_steer_ramp, false,") != std::string::npos);  // quick steering is off unless asked for
    std::ifstream exposure(here + "../../../tools/settings_exposure.toml");
    std::stringstream text;
    text << exposure.rdbuf();
    CHECK(bool(exposure) && text.str().find("0.20 s to full lock") != std::string::npos);
}

void TestIdleWakeWiring() {
    std::string here = __FILE__;
    const auto slash = here.find_last_of("/\\");
    here = slash == std::string::npos ? "" : here.substr(0, slash + 1);
    const auto text_of = [&](const char* name) {
        std::ifstream in(here + name, std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        CHECK(bool(in));
        return text.str();
    };
    const std::string camera = text_of("../camera/camera_look.cpp");
    const std::string trace = text_of("steering_trace.cpp");
    const std::string look = text_of("mouse_look.cpp");
    CHECK(camera.find("larecomp::mouselook::LookWakes(active, dx, dy)") != std::string::npos &&
          camera.find("larecomp::mouselook::NoteLookWake()") != std::string::npos);
    CHECK(trace.find("larecomp::mouselook::LookWakeFresh()") != std::string::npos &&
          trace.find("larecomp::guest::Call<uint32_t>(__imp__rex_sub_822A3998, players, 0u)") != std::string::npos);
    CHECK(trace.find("ReadGuestU32(base, player + kControlOffset)") != std::string::npos &&
          trace.find("WriteGuestF32(base, control + kIdleTimer, 0.0f)") != std::string::npos &&
          trace.find("KeepAwakeFromMouse(base, ctx.r3.u32)") == std::string::npos);
    const size_t control_arg = trace.find("const uint32_t control_arg = ctx.r3.u32;");
    const size_t call = trace.find("__imp__rex_sub_822A2988(ctx, base);");
    const size_t keep_awake = trace.find("KeepAwakeFromMouse(base, control_arg);");
    CHECK(control_arg != std::string::npos && call != std::string::npos && keep_awake != std::string::npos &&
          control_arg < call && call < keep_awake);
    CHECK(look.find("void NoteLookWake() {") != std::string::npos && look.find("bool LookWakeFresh() {") != std::string::npos && look.find("g_look_wake_ns.store") != std::string::npos);
}

}  // namespace

int main() {
    TestCaptureFocus();
    TestLookWakes();
    TestDeltaSum();
    TestSensitivityRule();
    TestLookAngles();
    TestPadLimitResolution();
    TestPadTuneAndLift();
    TestRange();
    TestParked();
    TestSwing();
    TestTakeOverAndDevice();
    TestCarMotion();
    TestPauseWhileParked();
    TestCarJump();
    TestCarTwoCameras();
    TestCarFast();
    TestDecide();
    TestMenuDrag();
    TestDragTurn();
    TestOrbitTurnUnits();
    TestLookBackKeep();
    TestDeviceAloneAndSticks();
    TestGate();
    TestSteerRamp();
    TestSteerAxis();
    TestSteerGateBehavior();
    TestSteerSettingDefault();
    TestIdleWakeWiring();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
