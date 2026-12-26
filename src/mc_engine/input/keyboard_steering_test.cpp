#include "mouse_look_core.h"
#include "synthetic_start.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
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
    using larecomp::keyboard_steering::SteeringSnapshot;
    using larecomp::keyboard_steering::InputsFromSnapshot;
    Check(IsPlayerControl(0, 42, 42), "the control belongs to the local player's physics");
    Check(!IsPlayerControl(1, 42, 42), "another player cannot claim the local control");
    Check(!IsPlayerControl(0, 42, 43), "a different vehicle cannot claim the local control");
    Check(!IsPlayerControl(0, 0, 0), "missing player physics cannot claim the control");
    FrameSource f;
    const auto allowed = [&](bool local = true, bool down = true, bool focused = true,
                             bool overlay = false, bool wheel = false, bool enabled = true) {
        SteeringSnapshot snapshot{};
        snapshot.poll = f.Poll();
        snapshot.local_control = true;
        auto in = InputsFromSnapshot(snapshot);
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
    f.FinalPoll(0, true, true, false, 10, 10);
    Check(!allowed(), "a poll outside the update cannot claim steering");
    f.Begin();
    Check(!allowed(), "a new update requires a fresh local poll");
    f.FinalPoll(0, true, true, false, 10, 10);
    Check(allowed(), "winning keyboard axis enables correction");
    Check(f.MaybeKeyboard(), "winning local poll reaches the fast path");
    f.FinalPoll(1, true, false, false, 0, 0);
    Check(allowed() && f.MaybeKeyboard(), "remote polls do not replace the local poll");
    f.FinalPoll(0xff, false, true, false, 10, 10);
    Check(!allowed() && !f.MaybeKeyboard(), "failed any-user poll clears ownership");
    f.FinalPoll(0, true, true, false, 10, 10);
    Check(!allowed(false), "remote player uses game rate");
    Check(!allowed(true, false), "key release uses game rate");
    Check(!allowed(true, true, false), "focus loss uses game rate");
    Check(!allowed(true, true, true, true), "overlay uses game rate");
    Check(!allowed(true, true, true, false, true), "wheel uses game rate");
    Check(!allowed(true, true, true, false, false, false), "disabled ramp uses game rate");
    f.FinalPoll(0, true, false, false, 10, 10);
    Check(!allowed(), "pad takeover in the same update clears ownership");
    f.FinalPoll(0, true, true, true, 10, 10);
    Check(!allowed() && !f.MaybeKeyboard(), "synthetic pad input cannot claim keyboard correction");
    f.FinalPoll(0, true, true, false, 11, 10);
    Check(!allowed() && !f.MaybeKeyboard(), "a later axis replacement clears ownership");
    f.FinalPoll(0, true, true, false, 10, 10);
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
    Check(ReplayPlaying(0x0c), "playback combined with other flags is protected");
    Check(!ReplayPlaying(0x11) && !ReplayPlaying(0x01) && !ReplayPlaying(0x05), "recording and idle are not playback");
    Check(!AllowKeyboardAxis(true) && AllowKeyboardAxis(false), "keyboard axis is merged only outside replay");
    Check(FreshWheel(true, 1, 500000001), "fresh wheel at expiry boundary");
    Check(!FreshWheel(true, 1, 500000002), "stale wheel expires");
    Check(!FreshWheel(false, 1, 2), "gamepad mode disables wheel");
    Check(!FreshWheel(true, 0, 2), "missing wheel sample");
    Check(!FreshWheel(true, 3, 2), "future wheel sample");
}

static larecomp::keyboard_steering::SteeringSnapshot GoodSnapshot() {
    using namespace larecomp::keyboard_steering;
    SteeringSnapshot good{};
    good.poll = {.in_update=true, .local=true, .keyboard_won=true, .valid=true,
                 .final_axis=12000, .keyboard_axis=12000};
    good.local_control = good.pressed = good.focused = good.keyboard_enabled = good.ramp_enabled = true;
    good.bindings[1] = good.held_keys[1] = uint64_t(1) << 1;
    good.poll_release = good.current_release = 10;
    good.physics = good.player_physics = 42;
    return good;
}

// The keys at the game's speed: they hand over full lock and the car approaches it at the game's own rate, so a held key and a stick
// pushed all the way give the same curve, and a tap is a small correction without a ramp of ours.
void TestGameSpeed() {
    auto keys = GoodSnapshot();
    keys.ramp_enabled = false;
    const float rate = float(larecomp::keyboard_steering::ApplyRate(1.6, keys));
    Check(rate == 1.6f && !larecomp::keyboard_steering::KeyboardOwnsRate(larecomp::keyboard_steering::InputsFromSnapshot(keys)),
          "game speed keys leave the rate alone, so nothing is noted for the replay");
    larecomp::mouselook::SteerParams game;
    game.game_speed = true;
    float axis = 0, car = 0, stick = 0;
    bool same = true;
    for (int ms = 0; ms < 700; ++ms) {
        axis = larecomp::mouselook::StepSteer(axis, 1, .001f, game);
        car = Approach(car, axis, rate, .001f);
        stick = Approach(stick, 1.0f, 1.6f, .001f);
        same = same && car == stick;
    }
    Check(same && car > .99f, "a held key follows the curve of a stick pushed fully");
    const float held = car;
    axis = larecomp::mouselook::StepSteer(axis, -1, .001f, game);
    car = Approach(car, axis, rate, .001f);
    Check(axis == -1.f && std::fabs(car - (held - .0016f)) < .00001f, "the opposite key goes across from where the wheels are");
    axis = car = 0;
    for (int ms = 0; ms < 50; ++ms) {
        axis = larecomp::mouselook::StepSteer(axis, 1, .001f, game);
        car = Approach(car, axis, rate, .001f);
    }
    Check(std::fabs(car - .08f) < .001f, "a 50 ms tap turns the wheels a little");
}

void TestRawSnapshot() {
    using namespace larecomp::keyboard_steering;
    const auto good = GoodSnapshot();
    Check(KeyboardOwnsRate(InputsFromSnapshot(good)), "raw local keyboard snapshot owns rate");
    Check(ApplyRate(1.6, good) == 4096, "raw keyboard snapshot applies rate");
    auto bad = [&](SteeringSnapshot s, const char* label) {
        Check(!KeyboardOwnsRate(InputsFromSnapshot(s)) && ApplyRate(1.6, s) == 1.6, label);
    };
    auto s=good; s.poll.in_update=false; bad(s,"snapshot outside update");
    s=good; s.poll.local=false; bad(s,"snapshot nonlocal poll");
    s=good; s.poll.keyboard_won=false; bad(s,"snapshot pad wins");
    s=good; s.poll.synthetic=true; bad(s,"snapshot synthetic poll");
    s=good; s.poll.valid=false; bad(s,"snapshot invalid poll");
    s=good; ++s.poll.final_axis; bad(s,"snapshot final axis replaced");
    s=good; s.local_control=false; bad(s,"snapshot nonlocal control");
    s=good; s.index=1; bad(s,"snapshot remote index");
    s=good; s.player_physics=43; bad(s,"snapshot different player car");
    s=good; s.physics=s.player_physics=0; bad(s,"snapshot missing physics");
    s=good; s.pressed=false; bad(s,"snapshot key not pressed");
    s=good; s.held_keys[1]=0; bad(s,"snapshot bound key released");
    s=good; s.held_keys[1]=uint64_t(1)<<2; bad(s,"snapshot unrelated key held");
    s=good; ++s.current_release; bad(s,"snapshot key released after poll");
    s=good; s.focused=false; bad(s,"snapshot focus lost");
    s=good; s.overlay=true; bad(s,"snapshot overlay");
    s=good; s.menu=true; bad(s,"snapshot menu");
    s=good; s.keyboard_enabled=false; bad(s,"snapshot keyboard disabled");
    s=good; s.ramp_enabled=false; bad(s,"snapshot ramp disabled");
    s=good; s.wheel_present=true; bad(s,"snapshot physical wheel");
    s=good; s.wheel_on=true; bad(s,"snapshot wheel emulation");
    s=good; s.replay_playing=true; bad(s,"snapshot replay");
    s=good; s.bindings[0]=s.held_keys[0]=1; s.bindings[1]=s.held_keys[1]=0;
    Check(KeyboardOwnsRate(InputsFromSnapshot(s)), "held binding in another word");
}

// Independent model of the branch selection and bounded updates at 822A16A0,
// 822A16C0 and 822A16E4, including the final output clamp. Both threshold
// comparisons use the same threshold; mixed-sign inputs are not symmetric.
float GuestStep(float value, float target, float threshold, float speed_factor,
                float approach_rate, float direct_rate, float dt, int& branch) {
    const bool approach = (value <= threshold && target <= threshold && target <= value) ||
                          (value >= threshold && target >= threshold && target >= value);
    if (approach) {
        branch = 0;
        value = Approach(value, target * speed_factor, approach_rate, dt);
    } else if (value < target) {
        branch = 1;
        value = std::min(value + direct_rate * dt, target);
    } else {
        branch = 2;
        value = std::max(value - direct_rate * dt, target);
    }
    return std::clamp(value, -1.f, 1.f);
}

void TestGuestBranches() {
    using namespace larecomp::keyboard_steering;
    auto keyboard = GoodSnapshot(), pad = keyboard;
    pad.poll.keyboard_won = false;
    const float fast = float(ApplyRate(1.6, keyboard));
    const float normal = float(ApplyRate(1.6, pad));
    struct Case { float start, target, threshold, factor, expected; };
    const Case cases[] = {{.5f,.8f,.3f,.5f,.4f}, {-.5f,.8f,.3f,.5f,.8f},
                          {.5f,-.8f,.3f,.5f,-.8f}};
    for (int wanted = 0; wanted < 3; ++wanted) {
        const auto c = cases[wanted];
        int branch = -1;
        const float value = GuestStep(c.start,c.target,c.threshold,c.factor,fast,fast,.01f,branch);
        Check(branch == wanted && std::fabs(value-c.expected) < .00001f, "guest branch reaches its own target");
        const float bounded = GuestStep(c.start,c.target,c.threshold,c.factor,normal,normal,.01f,branch);
        Check(std::fabs(bounded-c.expected) > .01f, "guest branch retains normal bounded rate");
        const float short_step = GuestStep(c.start,c.target,c.threshold,c.factor,fast,fast,.0001f,branch);
        Check(std::fabs(short_step-c.start) > .09f, "guest branch uses the full keyboard rate");
    }
    int branch = -1;
    Check(GuestStep(0.f,2.f,.3f,1.f,fast,fast,.01f,branch) == 1.f, "guest output clamps to full lock");
    Check(GuestStep(0.f,-2.f,.3f,1.f,fast,fast,.01f,branch) == -1.f, "guest output clamps to negative full lock");
    GuestStep(.3f,.8f,.3f,1.f,normal,normal,.01f,branch);
    Check(branch == 0, "threshold equality selects approach");
    struct RateCase { float start, target, factor, fast_value, normal_value, mid_value; int branch; };
    const RateCase rates[] = {
        {.5f,.9f,.9f,.54096f,.500016f,.509f,0},
        {-.5f,-.8f,.5f,-.45904f,-.499984f,-.491f,0},
        {-.5f,.8f,.5f,-.45904f,-.499984f,-.491f,1},
        {.5f,-.8f,.5f,.45904f,.499984f,.491f,2},
        {.2f,-.8f,.5f,.15904f,.199984f,.191f,0},
        {-.2f,.8f,.5f,-.15904f,-.199984f,-.191f,1},
    };
    for (const auto c : rates) {
        for (const auto sample : {std::pair{fast,c.fast_value}, std::pair{normal,c.normal_value}, std::pair{900.f,c.mid_value}}) {
            const float actual = GuestStep(c.start,c.target,.3f,c.factor,sample.first,sample.first,.00001f,branch);
            Check(branch == c.branch && std::fabs(actual-sample.second) < .000001f, "guest branch and exact rate step");
        }
    }
}

int main() {
    TestTapsAndHold();
    TestReversalAndInstant();
    TestUncorrectedPath();
    TestRateOwnershipInputs();
    TestRawSnapshot();
    TestGameSpeed();
    TestGuestBranches();
    TestOwnershipAndLifetime();
    TestSyntheticPadSignal();
    std::printf("keyboard_steering_test: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
