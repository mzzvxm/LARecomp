// A check of mouse look's and keyboard steering's pure rules (mouse_look_core.h) that needs no game: the raw delta sum, the relative-mode gate, the look angles and their
// return behind the car, the sensitivity rule, the steering ramp.
//   cmake --build <dir> --target larecomp_mouse_look_test, then run it (exit 0 = passed).
// Or by hand: clang++ -std=c++20 -I src/mc_engine src/mc_engine/input/mouse_look_test.cpp -o mouse_look_test

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "mouse_look_core.h"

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
    ApplyPadLookLimits(pad, ResolvePadLookLimits(true, 1.30f, 0.90f, 0.15f, 0.08f));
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
    CHECK(Near(PadLookYaw(9.0f, t.limits), 1.30, 1e-6) && Near(PadLookYaw(-9.0f, t.limits), -1.05, 1e-6));
    // A newer tune with a corrupt lerp still supplies its limits, with the default lerp.
    tunes[1].lerp = 1.5f;
    const PadLookTune fallback = ResolveNewestPadTune(tunes, 2);
    CHECK(Near(fallback.limits.pitch_limit_up, 0.20, 1e-6) && Near(fallback.lerp, 0.2, 1e-6));
    const PadLookTune empty = ResolveNewestPadTune(tunes + 2, 1);
    CHECK(Near(empty.limits.pitch_limit_up, 0.10, 1e-6) && Near(empty.lerp, 0.2, 1e-6));
}

// The view comes back behind the car after a short idle, as the game's own lookaround does (LookaroundDelayTime, then LookaroundDecayRate).
void TestRecentre() {
    LookParams p;  // 0.35 s, rate 4 per second
    for (float dt : {1.0f / 30.0f, 1.0f / 60.0f, 1.0f / 144.0f, 1.0f / 240.0f}) {
        LookState s;
        StepLook(s, true, 200.0f, 20.0f, dt, p);  // look: yaw 0.7, pitch 0.07
        const float yaw0 = s.yaw, pitch0 = s.pitch;
        CHECK(Near(yaw0, 0.7, 1e-5) && Near(pitch0, 0.07, 1e-5));
        // Still for under the delay: the view stays.
        float t = 0.0f;
        while (t < 0.30f) {
            StepLook(s, true, 0.0f, 0.0f, dt, p);
            t += dt;
        }
        CHECK(s.yaw == yaw0 && s.pitch == pitch0);
        // Past the delay it eases back by the same fraction per second at any frame rate: after 1 s more only exp(-4) = 1.8 % is left.
        while (t < 0.35f + 1.0f) {
            StepLook(s, true, 0.0f, 0.0f, dt, p);
            t += dt;
        }
        CHECK(s.yaw < yaw0 * 0.03f && s.yaw > yaw0 * 0.012f);
        CHECK(s.pitch < pitch0 * 0.03f && s.pitch > pitch0 * 0.012f);
        // ... and it ends exactly at zero, not at a tiny number (the exponential never arrives on its own).
        while (t < 6.0f) {
            StepLook(s, true, 0.0f, 0.0f, dt, p);
            t += dt;
        }
        CHECK(s.yaw == 0.0f && s.pitch == 0.0f);
    }

    // Moving again before the delay is up keeps the view where the hand put it.
    LookState s;
    StepLook(s, true, 100.0f, 0.0f, 1.0f / 60.0f, p);
    for (int i = 0; i < 12; ++i) StepLook(s, true, 0.0f, 0.0f, 1.0f / 60.0f, p);  // 0.2 s still
    StepLook(s, true, 10.0f, 0.0f, 1.0f / 60.0f, p);
    CHECK(Near(s.yaw, 0.385, 1e-5));
    for (int i = 0; i < 12; ++i) StepLook(s, true, 0.0f, 0.0f, 1.0f / 60.0f, p);
    CHECK(Near(s.yaw, 0.385, 1e-5));  // the clock started over

    // A delay of 0 starts the return at once (the row's OFF).
    LookParams now = p;
    now.return_delay = 0.0f;
    LookState z;
    StepLook(z, true, 100.0f, 0.0f, 1.0f / 60.0f, now);
    StepLook(z, true, 0.0f, 0.0f, 1.0f / 60.0f, now);
    CHECK(z.yaw < 0.35f);

    // Not engaged (a controller took over, a menu opened, the setting is off): the view eases back at once, with no delay, and the idle clock is reset.
    LookState off;
    StepLook(off, true, 100.0f, 0.0f, 1.0f / 60.0f, p);
    const float before = off.yaw;
    StepLook(off, false, 0.0f, 0.0f, 1.0f / 60.0f, p);
    CHECK(off.yaw < before && off.yaw > 0.0f && off.idle == 0.0f);
    // The deltas of a tick that is not engaged are ignored.
    LookState ignored;
    StepLook(ignored, false, 500.0f, 500.0f, 1.0f / 60.0f, p);
    CHECK(ignored.yaw == 0.0f && ignored.pitch == 0.0f);
}

void TestPadStickAndGameReturn() {
    PadLookLimits l;
    l.pitch_limit_up = 0.12f;
    l.pitch_limit_down = 0.08f;
    CHECK(PadLookStickY(0.0f, l) == 0);
    CHECK(PadLookStickY(-0.12f, l) == 32767);
    CHECK(PadLookStickY(0.08f, l) == -32767);
    CHECK(PadLookStickY(-1.0f, l) == 32767 && PadLookStickY(1.0f, l) == -32767);
    CHECK(PadLookStickY(-0.06f, l) == 16384);  // half of the upward limit
    CHECK(Near(PadLookPitchFromLift(0.75f, l), -0.12f, 1e-6f));
    CHECK(Near(PadLookPitchFromLift(-0.75f, l), 0.08f, 1e-6f));
    CHECK(Near(PadLookPitchFromLift(0.0f, l), 0.0f, 1e-6f));
    // A tighter pitch cap scales the injected stick against the game's full lift, not the capped angle.
    PadLookLimits game_limits;  // 0.10 each
    CHECK(PadLookStickY(-0.05f, game_limits) == 16384);
    LookParams capped;
    capped.game_returns = true;
    capped.pitch_limit_up = capped.pitch_limit_down = 0.05f;
    LookState capped_state;
    capped_state.pitch = -0.05f;
    const BoomLookWrite held = DecideBoomLookWrite(true, true, capped_state, capped, capped_state.pitch, game_limits);
    CHECK(!held.released && held.stick_y == 16384);
    capped_state.idle = 1.0f;
    const BoomLookWrite released = DecideBoomLookWrite(true, true, capped_state, capped, capped_state.pitch, game_limits);
    CHECK(released.released && released.stick_y == 0);
    CHECK(!DecideBoomLookWrite(false, true, capped_state, capped, -0.05f, game_limits).released);
    CHECK(DecideBoomLookWrite(false, true, capped_state, capped, -0.05f, game_limits).stick_y == 0);
    const BoomLookWrite no_boom = DecideBoomLookWrite(true, false, capped_state, capped, -0.05f, game_limits);
    CHECK(!no_boom.released && no_boom.stick_y == 0);
    // Stale stick Y and context gate.
    CHECK(RoadLookStickAllowed(true, false, true, true));
    CHECK(!RoadLookStickAllowed(false, false, true, true));
    CHECK(!RoadLookStickAllowed(true, true, true, true));
    CHECK(!RoadLookStickAllowed(true, false, false, true));
    CHECK(!RoadLookStickAllowed(true, false, true, false));
    CHECK(LiveRoadLookStickY(32767, 1000, 1000) == 32767);
    CHECK(LiveRoadLookStickY(32767, 1000, 1100) == 32767);
    CHECK(LiveRoadLookStickY(32767, 1000, 1101) == 0);
    CHECK(LiveRoadLookStickY(0, 1000, 1000) == 0);
    CHECK(LiveRoadLookStickY(32767, 0, 1000) == 0);
    CHECK(LiveRoadLookStickY(32767, 1100, 1000) == 0);
    // Boom tracking: only the boom whose fields move is live; a dead boom holding our raw write is identifiable and clearable.
    BoomLookTrack tr;
    CHECK(!BoomLookObserve(tr, 0.0f, 0.0f));  // first look never counts as movement
    CHECK(BoomLookObserve(tr, 0.5f, 0.0f));
    CHECK(!BoomLookObserve(tr, 0.5f, 0.0f));
    CHECK(BoomLookObserve(tr, 0.5f, 0.75f));
    BoomLookNoteWrite(tr, 1.25f);
    CHECK(BoomLookHoldsWrite(tr, 1.25f));
    CHECK(!BoomLookHoldsWrite(tr, 1.0f));  // producer's 0.8 lerp means the live boom moved
    BoomLookNoteCleared(tr);
    CHECK(!BoomLookHoldsWrite(tr, 0.0f));
    CHECK(!BoomLookObserve(tr, NAN, 0.0f));
    CHECK(!BoomLookHoldsWrite(tr, NAN));
    // The live boom hands over when another boom starts moving and the old one stops; the old boom is the one that is
    // cleared (release action), and the live boom is left alone.
    BoomLookTable table;
    CHECK(!table.Observe(0xA, 0.0f, 0.0f, 10));
    CHECK(table.Observe(0xA, 0.5f, 0.0f, 20));
    CHECK(table.IsLive(0xA) && table.ShouldDrive(0xA) && !table.ShouldDrive(0xB));
    CHECK(!table.Observe(0xB, 0.0f, 0.0f, 30));
    CHECK(table.IsLive(0xA));
    CHECK(table.Observe(0xB, 0.5f, 0.0f, 40));
    CHECK(table.IsLive(0xB) && table.ShouldDrive(0xB) && !table.ShouldDrive(0xA));
    CHECK(DecideBoomLookRelease(table.IsLive(0xA), true) == BoomLookReleaseAction::Zero);
    CHECK(DecideBoomLookRelease(table.IsLive(0xB), true) == BoomLookReleaseAction::Leave);
    CHECK(DecideBoomLookRelease(false, false) == BoomLookReleaseAction::Leave);
    CHECK(DecideBoomLookRelease(true, false) == BoomLookReleaseAction::Leave);
    // A rig change forgets the live choice: an unknown/new boom can be driven before it has moved.
    table.ResetLive();
    CHECK(!table.IsLive(0xB) && table.ShouldDrive(0xB) && table.ShouldDrive(0xC));
    CHECK(!table.Observe(0xC, 0.0f, 0.0f, 50));
    CHECK(table.ShouldDrive(0xC));
    CHECK(table.Observe(0xC, 0.5f, 0.0f, 60));
    CHECK(table.IsLive(0xC) && !table.ShouldDrive(0xB) && !table.ShouldDrive(0xA));
    // The table keeps eight booms and evicts the one not seen for longest when a ninth arrives.
    BoomLookTable full;
    for (uint32_t i = 0; i < uint32_t(kBoomLookSlots); ++i) {
        full.Observe(0x100 + i, 0.0f, 0.0f, int64_t(i + 1));
    }
    CHECK(full.Size() == kBoomLookSlots);
    full.Observe(0x100, 0.0f, 0.0f, 100);  // keeps slot 0 newest before the eviction below
    uint32_t evicted = 0;
    BoomLookTrack evicted_track;
    full.Observe(0x200, 0.0f, 0.0f, 110, &evicted, &evicted_track);
    CHECK(evicted == 0x101 && full.Size() == kBoomLookSlots);
    CHECK(full.Find(0x101) == nullptr && full.Find(0x200) != nullptr);
    CHECK(full.Find(0x100) != nullptr && full.Find(0x200)->last_seen == 110);
    // The yaw clamp follows the active rig: orbiting rigs use the pan limits, mounted rigs the lookaround limits.
    PadTuneFields rig_tune_fields[1] = {};
    rig_tune_fields[0].complete = true;
    rig_tune_fields[0].pan_left = rig_tune_fields[0].pan_right = 1.25f;
    rig_tune_fields[0].limit_left = 0.75f;
    rig_tune_fields[0].limit_right = 0.90f;
    rig_tune_fields[0].limit_up = rig_tune_fields[0].limit_down = 0.10f;
    rig_tune_fields[0].lerp = 0.2f;
    const PadLookTune rt = ResolveNewestPadTune(rig_tune_fields, 1);
    const PadLookLimits orbit = PadLookLimitsForRig(rt, 4);
    const PadLookLimits in_place = PadLookLimitsForRig(rt, 1);
    const PadLookLimits bumper = PadLookLimitsForRig(rt, 0);
    CHECK(Near(orbit.yaw_limit_left, 1.25f, 1e-6f) && Near(orbit.yaw_limit_right, 1.25f, 1e-6f));
    CHECK(Near(in_place.yaw_limit_left, 0.75f, 1e-6f) && Near(in_place.yaw_limit_right, 0.90f, 1e-6f));
    CHECK(Near(bumper.yaw_limit_left, 0.785398163f, 1e-6f) && Near(bumper.yaw_limit_right, 0.785398163f, 1e-6f));
    CHECK(Near(PadLookYaw(-2.0f, orbit), -1.25f, 1e-6f) && Near(PadLookYaw(-2.0f, in_place), -0.90f, 1e-6f));
    CHECK(Near(PadLookYaw(2.0f, orbit), 1.25f, 1e-6f) && Near(PadLookYaw(2.0f, in_place), 0.75f, 1e-6f));
    CHECK(Near(PadLookYaw(-2.0f, bumper), -0.785398163f, 1e-6f) && Near(PadLookYaw(2.0f, bumper), 0.785398163f, 1e-6f));
    CHECK(Near(PadLookLimitsForRig(rt, 1).pitch_limit_up, 0.10f, 1e-6f));
    // A live boom that stops being seen expires after 250 ms and the next boom is driven again.
    BoomLookTable expiring;
    CHECK(!expiring.Observe(0xA, 0.0f, 0.0f, 1000));
    CHECK(expiring.Observe(0xA, 0.5f, 0.0f, 2000) && expiring.IsLive(0xA));
    CHECK(!expiring.ExpireLive(2000 + 249'000'000));
    CHECK(expiring.IsLive(0xA));
    CHECK(expiring.ExpireLive(2000 + 251'000'000));
    CHECK(!expiring.IsLive(0xA) && expiring.ShouldDrive(0xB));
    CHECK(!expiring.Observe(0xB, 0.0f, 0.0f, 252'000'000));
    CHECK(expiring.ShouldDrive(0xB));
    CHECK(expiring.Observe(0xB, 0.5f, 0.0f, 253'000'000) && expiring.IsLive(0xB));
    // Two booms that both change every tick: each drives itself and the last mover is the single live one.
    BoomLookTable both;
    both.Observe(0xA, 0.0f, 0.0f, 1);
    both.Observe(0xB, 0.0f, 0.0f, 1);
    CHECK(both.Observe(0xA, 0.5f, 0.0f, 2) && both.IsLive(0xA) && both.ShouldDrive(0xA));
    CHECK(both.Observe(0xB, 0.5f, 0.0f, 3) && both.IsLive(0xB) && both.ShouldDrive(0xB) && !both.ShouldDrive(0xA));
    CHECK(both.Observe(0xA, 1.0f, 0.0f, 4) && both.IsLive(0xA) && both.ShouldDrive(0xA) && !both.ShouldDrive(0xB));
    CHECK(both.Observe(0xB, 1.0f, 0.0f, 5) && both.IsLive(0xB) && !both.IsLive(0xA) && both.ShouldDrive(0xB));
    // The boom's own return: after the delay StepLook holds the target and the game's producer swings cs452/456 back.
    LookParams p;
    p.game_returns = true;
    ApplyPadLookLimits(p, l);
    LookState s;
    StepLook(s, true, LookCountsX(-1000.0f), LookCountsY(-1000.0f), 1.0f / 60.0f, p);
    const float yaw = s.yaw, pitch = s.pitch;
    CHECK(yaw > 1.0f && pitch < -0.08f && !LookReturnsThroughGame(s, p));
    for (int i = 0; i < 30; ++i) StepLook(s, true, 0.0f, 0.0f, 1.0f / 60.0f, p);
    CHECK(LookReturnsThroughGame(s, p) && s.yaw == yaw && s.pitch == pitch);  // held for the game to return, not eased here
    StepLook(s, true, LookCountsX(10.0f), 0.0f, 1.0f / 60.0f, p);
    CHECK(!LookReturnsThroughGame(s, p) && s.yaw != yaw);  // a new move takes it back at the current angle
    LookParams old;
    LookState t;
    StepLook(t, true, 100.0f, 0.0f, 1.0f / 60.0f, old);
    for (int i = 0; i < 60; ++i) StepLook(t, true, 0.0f, 0.0f, 1.0f / 60.0f, old);
    CHECK(t.yaw < 0.35f && t.yaw > 0.0f);  // the matrix fallback still eases itself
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
        gate.Advance(1, .1f, p, true, false, overlay);
    };
    CHECK(!capture());
    feed(); CHECK(gate.Axis(capture()) > 0);
    browser = true;
    CHECK(capture()); feed(); CHECK(gate.Axis(false) == 0);
    browser = false; ui = true;
    CHECK(capture()); feed(); CHECK(gate.Axis(false) == 0);
    browser = true; CHECK(capture());
    browser = false; ui = false;
    CHECK(gate.Enabled(true, false, false));
    CHECK(gate.Advance(1, .1f, p, true, false, false).axis > 0);
    CHECK(gate.Axis(false) > 0);
    gate.Focus(false);
    CHECK(!gate.Focused() && gate.Axis(false) == 0);
    CHECK(gate.Advance(1, .1f, p, true, false, false).axis == 0);
    gate.Focus(true);
    CHECK(gate.Advance(1, .01f, p, true, false, false).value < .06f);
    CHECK(gate.Axis(false) > 0);  // the new epoch must be published with the axis
    CHECK(gate.Axis(true) == 0);
    browser = true; CHECK(gate.Axis(capture()) == 0);
    browser = false; ui = true; CHECK(gate.Axis(capture()) == 0);
    ui = false;
    CHECK(gate.Advance(1, .1f, p, true, false, true).axis == 0);
    CHECK(gate.Advance(1, .1f, p, true, true, false).axis == 0);
    CHECK(gate.Advance(1, .1f, p, false, false, false).axis == 0);
    CHECK(gate.Advance(1, .1f, p, true, false, false).axis > 0);
    gate.Focus(false);
    gate.Focus(true);  // focus can return between polls
    CHECK(gate.Advance(1, .01f, p, true, false, false).value < .06f);
    CHECK(gate.Axis(false) > 0);

    // A poll started before focus loss must not publish into the new epoch.
    gate.AdvanceWith(1, .1f, p, true, false, false, [&] { gate.Focus(false); gate.Focus(true); });
    CHECK(gate.Axis(false) == 0);
    CHECK(gate.Advance(1, .01f, p, true, false, false).axis > 0);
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
    std::ifstream exposure(here + "../../../tools/settings_exposure.toml");
    std::stringstream text;
    text << exposure.rdbuf();
    CHECK(bool(exposure) && text.str().find("0.20 s to full lock") != std::string::npos);
}

}  // namespace

int main() {
    TestCaptureFocus();
    TestDeltaSum();
    TestSensitivityRule();
    TestLookAngles();
    TestPadLimitResolution();
    TestPadTuneAndLift();
    TestRecentre();
    TestPadStickAndGameReturn();
    TestDecide();
    TestMenuDrag();
    TestGate();
    TestSteerRamp();
    TestSteerAxis();
    TestSteerGateBehavior();
    TestSteerSettingDefault();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
