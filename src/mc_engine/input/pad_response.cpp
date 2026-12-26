// STEERING RESPONSE and TRIGGER RESPONSE: how far a controller's stick and triggers move before the car answers.
//
// The game takes a tenth off the stick and each trigger twice over, so nothing happens up to about a fifth of the travel, and
// then raises the steering to the vehicle's own power. The other choices replace those in the vehicle's control update only
// (pad_response_core.h): the pad's state is never touched, so menus, the map, photo mode, the garage and the vinyl editor read
// what they always read. The player's own stick dead zone has already been applied to that state (hooks/stick_deadzone.cpp).
//
// What the update works out here is what the game records for a replay (sub_822A1B78), and a replay writes the recorded
// controls over its own reading (sub_822A0A38), so a replay plays back what the car got.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "pad_response.h"

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <array>
#include <cmath>

#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/keyboard_native.h"
#include "mc_engine/wheel/wheel_input.h"
#include "pad_response_core.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__rex_sub_8260C5C8);  // takes a dead zone (f2) off a value (f1) and stretches the rest back to 1
REX_EXTERN(__imp__rex_sub_823DC480);  // pow(f1, f2)

namespace mc::pad_response {
namespace {

constexpr uint32_t kRecorderPtr = 0x828CCFC4, kRecorderMode = 76;
constexpr uint8_t kPlaying = 0x40;
constexpr uint32_t kControlIndex = 96, kControlWheel = 76, kControlThrottle = 12, kControlBrake = 16, kControlSteer = 24,
                   kControlTarget = 84;

// For the log: each input as the read gave it, the game's dead zone and power, and what came out of the power.
struct Trace {
    double read = 0, zone = 0, power = 0, out = 0;
};

struct Update {
    uint8_t* base = nullptr;
    uint32_t control = 0;
    bool resolved = false;
    Settings settings;
    Input reading = Input::kNone;  // while the game is inside that input's read
    std::array<Trace, 4> trace{};
};
thread_local Update g_update;

const Settings& Now() {
    if (!g_update.resolved) {
        g_update.resolved = true;
        const uint8_t* base = g_update.base;
        const uint32_t recorder = ReadGuestU32(base, kRecorderPtr);
        const Facts facts{.player = ReadGuestU32(base, g_update.control + kControlIndex) == 0,
                          .wheel = ReadGuestU32(base, g_update.control + kControlWheel) != 0xFFFFFFFFu,
                          .keyboard_steers = larecomp::keyboard::SteeringKeysHoldAxis(),
                          .replay = recorder && (base[recorder + kRecorderMode] & kPlaying),
                          .wheel_pedals = larecomp::wheel::PedalsFromWheel()};
        g_update.settings = Resolve({SteeringFrom(larecomp::settings::steering_response.Get()),
                                     TriggerFrom(larecomp::settings::trigger_response.Get())}, facts);
    }
    return g_update.settings;
}

void Log() {
    static std::array<float, 7> last{};
    static int lines = 0;
    const uint8_t* base = g_update.base;
    const uint32_t control = g_update.control;
    const auto& steer = g_update.trace[size_t(Input::kSteering)];
    const auto& brake = g_update.trace[size_t(Input::kBrake)];
    const auto& gas = g_update.trace[size_t(Input::kGas)];
    const std::array<float, 7> now{float(steer.read), float(gas.read), float(brake.read), ReadGuestF32(base, control + kControlTarget),
                                   ReadGuestF32(base, control + kControlThrottle), ReadGuestF32(base, control + kControlBrake),
                                   float(steer.out)};
    bool changed = false;
    for (size_t i = 0; i < now.size(); ++i) changed |= std::fabs(now[i] - last[i]) > 0.002f;
    if (!changed || lines >= 4000) return;
    last = now;
    ++lines;
    MC_INFO("[pad-response] steering={} trigger={} | stick read={:.4f} zone={:.4f} power={:.4f} curve={:.4f} target={:.4f} wheels={:.4f} | "
            "gas read={:.4f} zone={:.4f} power={:.4f} throttle={:.4f} | brake read={:.4f} zone={:.4f} power={:.4f} brake={:.4f}",
            int(g_update.settings.steering), int(g_update.settings.trigger), steer.read, steer.zone, steer.power, steer.out, now[3],
            ReadGuestF32(base, control + kControlSteer), gas.read, gas.zone, gas.power, now[4], brake.read, brake.zone, brake.power, now[5]);
}

}  // namespace

ControlScope::ControlScope(uint8_t* base, uint32_t control) {
    g_update = {};
    if (control) {
        g_update.base = base;
        g_update.control = control;
    }
}

ControlScope::~ControlScope() {
    if (g_update.resolved && larecomp::settings::pad_response_log.Get()) Log();
    g_update = {};
}

ReadScope::ReadScope(uint32_t returns_to) : input_(int(Input::kNone)) {
    if (!g_update.control) return;
    const Input input = ReadSite(returns_to);
    if (input == Input::kNone) return;
    input_ = int(input);
    Now();
    g_update.reading = input;
}

ReadScope::~ReadScope() {
    if (input_ != int(Input::kNone)) g_update.reading = Input::kNone;
}

void ReadScope::Done(double value) {
    if (input_ != int(Input::kNone)) g_update.trace[size_t(input_)].read = value;
}

}  // namespace mc::pad_response

extern "C" REX_FUNC(rex_sub_8260C5C8) {
    using namespace mc::pad_response;
    if (g_update.control) {
        const uint32_t returns_to = static_cast<uint32_t>(ctx.lr);
        if (const Input later = ZoneSite(returns_to); later != Input::kNone) {
            g_update.trace[size_t(later)].zone = ctx.f2.f64;
            ctx.f2.f64 = LaterZone(Now(), later, ctx.f2.f64);
        } else if (g_update.reading != Input::kNone) {
            ctx.f2.f64 = ReadZone(Now(), g_update.reading, ctx.f2.f64);
        }
    }
    __imp__rex_sub_8260C5C8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_823DC480) {
    using namespace mc::pad_response;
    const Input input = g_update.control ? CurveSite(static_cast<uint32_t>(ctx.lr)) : Input::kNone;
    if (input == Input::kNone) {
        __imp__rex_sub_823DC480(ctx, base);
        return;
    }
    auto& trace = g_update.trace[size_t(input)];
    trace.power = ctx.f2.f64;
    ctx.f2.f64 = Power(Now(), input, ctx.f2.f64);
    __imp__rex_sub_823DC480(ctx, base);
    trace.out = ctx.f1.f64;
}
#endif  // REXGLUE_HAS_XEO3_TARGET
