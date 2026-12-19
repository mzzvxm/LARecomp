#include "mouse_look_core.h"
#include "synthetic_start.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include "keyboard_steering_policy.h"

namespace {
int checks = 0, failed = 0;
void Check(bool ok, const char* name) {
    ++checks;
    if (!ok) { ++failed; std::printf("FAIL: %s\n", name); }
}

// Model the observed approach branch independently of the guest implementation:
// the game moves the current control toward its already-shaped target at a
// bounded rate. A 1.6/s rate was observed in the recorded free-roam trace.
float Approach(float value, float target, float rate, float dt) {
    const float distance = rate * dt;
    return value < target ? std::min(value + distance, target) : std::max(value - distance, target);
}

struct Model {
    float ramp = 0, car = 0;
    larecomp::mouselook::SteerParams params{};
    void Step(int dir, float dt, bool keyboard_wins = true) {
        ramp = larecomp::mouselook::StepSteer(ramp, dir, dt, params);
        const float rate = float(larecomp::keyboard_steering::AdjustRate(1.6, keyboard_wins && dir != 0));
        car = Approach(car, ramp, rate, dt);
    }
};

void TestTapsAndHold() {
    for (int duration : {30, 60, 100, 200}) {
        Model m;
        for (int ms = 0; ms < duration; ++ms) m.Step(-1, .001f);
        const float expected = std::min(float(duration) / 200.f, 1.f);
        char name[80];
        std::snprintf(name, sizeof name, "%d ms tap follows the key ramp", duration);
        Check(std::fabs(m.car + expected) < .015f, name);
    }
    Model held;
    for (int ms = 0; ms < 100; ++ms) held.Step(-1, .001f);
    Check(std::fabs(held.car + .5f) < .015f, "hold reaches half lock at 100 ms");
    for (int ms = 100; ms < 200; ++ms) held.Step(-1, .001f);
    Check(held.car < -.98f, "hold reaches full lock at 200 ms");
}

void TestReversalAndInstant() {
    Model m;
    for (int ms = 0; ms < 250; ++ms) m.Step(-1, .001f);
    for (int ms = 0; ms < 20; ++ms) m.Step(1, .001f);
    Check(m.car > .08f, "opposite press crosses centre within 20 ms");
    Model instant;
    instant.params.rise_s = 0;
    instant.Step(-1, 1.f / 60.f);
    Check(instant.car == -1.f, "zero rise reaches full lock in one poll");
}

void TestUncorrectedPath() {
    Check(larecomp::keyboard_steering::AdjustRate(1.6, false) == 1.6, "pad and wheel retain game rate");
    Model released;
    released.ramp = released.car = -1;
    released.Step(0, .01f);
    Check(std::fabs(released.car - Approach(-1.f, released.ramp, 1.6f, .01f)) < .0001f,
          "release uses the game rate");
}

void TestOwnershipAndLifetime() {
    using larecomp::keyboard_steering::FrameSource;
    using larecomp::keyboard_steering::IsPlayerControl;
    Check(IsPlayerControl(0, 42, 42), "the control belongs to the local player's physics");
    Check(!IsPlayerControl(1, 42, 42), "another player cannot claim the local control");
    Check(!IsPlayerControl(0, 42, 43), "a different vehicle cannot claim the local control");
    Check(!IsPlayerControl(0, 0, 0), "missing player physics cannot claim the control");
    FrameSource f;
    const auto allowed = [&](bool local = true, bool down = true, bool focused = true,
                             bool overlay = false, bool wheel = false, bool enabled = true) {
        auto in = f.Inputs();
        in.physics = 42;
        in.player_physics = local ? 42 : 43;
        in.pressed = in.held = down;
        in.release_current = true;
        in.focused = focused;
        in.overlay = overlay;
        in.wheel_present = wheel;
        in.keyboard_enabled = in.ramp_enabled = enabled;
        return larecomp::keyboard_steering::KeyboardOwnsRate(in);
    };
    f.FinalLocalPoll(true, false, true);
    Check(!allowed(), "a poll outside the update cannot claim steering");
    f.Begin();
    Check(!allowed(), "a new update requires a fresh local poll");
    f.FinalLocalPoll(true, false, true);
    Check(allowed(), "winning keyboard axis enables correction");
    Check(!allowed(false), "remote player uses game rate");
    Check(!allowed(true, false), "key release uses game rate");
    Check(!allowed(true, true, false), "focus loss uses game rate");
    Check(!allowed(true, true, true, true), "overlay uses game rate");
    Check(!allowed(true, true, true, false, true), "wheel uses game rate");
    Check(!allowed(true, true, true, false, false, false), "disabled ramp uses game rate");
    f.FinalLocalPoll(false, false, true);
    Check(!allowed(), "pad takeover in the same update clears ownership");
    f.FinalLocalPoll(true, true, true);
    Check(!allowed(), "synthetic pad input cannot claim keyboard correction");
    f.FinalLocalPoll(true, false, false);
    Check(!allowed(), "a later axis replacement clears ownership");
    f.FinalLocalPoll(true, false, true);
    f.End();
    Check(!allowed(), "end of update clears ownership");
    f.Begin();
    Check(!allowed(), "ownership cannot leak to the next update");
}

void TestSyntheticPadSignal() {
    namespace input = larecomp::input;
    uint8_t bytes[32]{};
    uint64_t failed = 1, ok = 0;
    bool applied = false;
    input::PressPadStart();
    { input::SyntheticPadScope scope(bytes, 0, 8, failed, &applied); }
    Check(!applied, "failed synthetic poll does not claim the axis");
    { input::SyntheticPadScope scope(bytes, 0, 8, ok, &applied); }
    Check(applied, "successful synthetic poll is reported to the final source check");
    for (int i = 0; i < 20 && input::Synthetic().Pending(); ++i)
        input::Synthetic().OnPoll(input::SyntheticNowMs() + 100000);
}

}

void TestRateOwnershipInputs() {
    using namespace larecomp::keyboard_steering;
    RateInputs good{.in_update=true, .key_won=true, .final_axis_matches=true,
        .local_control=true, .pressed=true, .held=true,
        .release_current=true, .focused=true, .keyboard_enabled=true, .ramp_enabled=true, .physics=42, .player_physics=42};
    Check(KeyboardOwnsRate(good), "local keyboard winner owns the rate");
    auto bad = [&](RateInputs input, const char* why) { Check(!KeyboardOwnsRate(input), why); };
    auto i = good; i.in_update=false; bad(i, "outside update");
    i=good; i.key_won=false; bad(i, "pad wins");
    i=good; i.final_axis_matches=false; bad(i, "final axis changed");
    i=good; i.synthetic=true; bad(i, "synthetic input");
    i=good; i.local_control=false; bad(i, "nonlocal poll");
    i=good; i.player_physics=43; bad(i, "other car");
    i=good; i.pressed=false; bad(i, "no steering press");
    i=good; i.held=false; bad(i, "steering released");
    i=good; i.release_current=false; bad(i, "release since poll");
    i=good; i.focused=false; bad(i, "focus lost");
    i=good; i.overlay=true; bad(i, "overlay captures keyboard");
    i=good; i.menu=true; bad(i, "menu open");
    i=good; i.keyboard_enabled=false; bad(i, "keyboard disabled");
    i=good; i.ramp_enabled=false; bad(i, "ramp disabled");
    i=good; i.wheel_present=true; bad(i, "real wheel");
    i=good; i.wheel_on=true; bad(i, "wheel emulation");
    i=good; i.replay_playing=true; bad(i, "replay playback retains the recorded steering rate");
    Check(ReplayPlaying(0x09) && ReplayPlaying(0x0d), "playback, including paused playback, is protected");
    Check(!ReplayPlaying(0x11) && !ReplayPlaying(0x01), "recording and idle are not playback");
    Check(!AllowKeyboardAxis(true) && AllowKeyboardAxis(false), "keyboard axis is merged only outside replay");
    Check(FreshWheel(true, 1, 500000001), "fresh wheel at expiry boundary");
    Check(!FreshWheel(true, 1, 500000002), "stale wheel expires");
    Check(!FreshWheel(false, 1, 2), "gamepad mode disables wheel");
    Check(!FreshWheel(true, 0, 2), "missing wheel sample");
    Check(!FreshWheel(true, 3, 2), "future wheel sample");
}

// The three guest branches use either a speed-scaled target or the raw target.
// Model the game's bounded move independently of the production rate decision.
void TestGuestBranches() {
    using namespace larecomp::keyboard_steering;
    RateInputs in{.in_update=true, .key_won=true, .final_axis_matches=true,
        .local_control=true, .pressed=true, .held=true,
        .release_current=true, .focused=true, .keyboard_enabled=true, .ramp_enabled=true, .physics=42, .player_physics=42};
    const float target = .8f, speed_factor = .5f, dt = .01f;
    for (int branch = 0; branch < 3; ++branch) {
        const float branch_target = branch == 0 ? target * speed_factor : target;
        const float start = branch == 2 ? 1.f : 0.f;
        const float rate = float(AdjustRate(1.6, KeyboardOwnsRate(in)));
        Check(std::fabs(Approach(start, branch_target, rate, dt) - branch_target) < 0.0001f,
              "keyboard rate reaches the chosen guest branch target");
        in.key_won = false;
        const float normal = float(AdjustRate(1.6, KeyboardOwnsRate(in)));
        Check(std::fabs(Approach(start, branch_target, normal, dt) - branch_target) > .01f,
              "other sources retain the bounded guest rate");
        in.key_won = true;
    }
}

int main() {
    TestTapsAndHold();
    TestReversalAndInstant();
    TestUncorrectedPath();
    TestRateOwnershipInputs();
    TestGuestBranches();
    TestOwnershipAndLifetime();
    TestSyntheticPadSignal();
    std::printf("keyboard_steering_test: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
