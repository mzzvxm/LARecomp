#include "mouse_look_core.h"
#include "synthetic_start.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

// The old implementation has no rate correction. Keeping a behavioral fallback
// lets these tests run against it and show the missing response as assertions.
#if __has_include("keyboard_steering_policy.h")
#include "keyboard_steering_policy.h"
#else
namespace larecomp::keyboard_steering {
inline double AdjustRate(double rate, bool) { return rate; }
}
#endif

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

#if __has_include("keyboard_steering_policy.h")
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
        return f.Allows(local, down, focused, overlay, wheel, enabled);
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

std::string Read(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

void TestProductionWiring() {
    std::string here = __FILE__;
    const auto slash = here.find_last_of("/\\");
    here = slash == std::string::npos ? "" : here.substr(0, slash + 1);
    const auto native = Read(here + "../keyboard_native.cpp");
    const auto wheel = Read(here + "../wheel/wheel_fake.cpp");
    const auto pacing = Read(here + "../hooks/frame_pacing.cpp");
    const auto trace = Read(here + "steering_trace.cpp");
    Check(native.find("return std::abs(int(value)) > std::abs(int(stick))") != std::string::npos,
          "the keyboard must actually beat the pad axis");
    Check(native.find("g_steer_poll_seq.load(std::memory_order_acquire) == g_steer_release_seq.load") != std::string::npos,
          "release invalidates the published steering press");
    Check(native.find("held |= g_keys.Held(id)") != std::string::npos,
          "a tap already released before polling uses the game rate");
    Check(native.find("g_steer_binding_bits[word].load") != std::string::npos &&
          native.find("for (int id : g_steer_left_ids) held") == std::string::npos,
          "the steering guard reads an atomic binding snapshot");
    Check(wheel.find("frame_source.FinalLocalPoll(") != std::string::npos &&
          wheel.find("synthetic, matches") != std::string::npos,
          "the final axis and synthetic override decide ownership");
    Check(pacing.find("frame_source.Begin()") < pacing.find("__imp__rex_sub_822C1FA8(ctx, base)") &&
          pacing.find("frame_source.End()") > pacing.find("__imp__rex_sub_822C1FA8(ctx, base)"),
          "ownership is bounded by the real game update");
    Check(trace.find("IsPlayerControl(") != std::string::npos &&
          trace.find("ApplyKeyboardRate(f2)") != std::string::npos &&
          trace.find("ApplyKeyboardRate(f13)") != std::string::npos,
          "all game rate branches are gated to the local control");
}
#endif
}

int main() {
    TestTapsAndHold();
    TestReversalAndInstant();
    TestUncorrectedPath();
#if __has_include("keyboard_steering_policy.h")
    TestOwnershipAndLifetime();
    TestSyntheticPadSignal();
    TestProductionWiring();
#endif
    std::printf("keyboard_steering_test: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
