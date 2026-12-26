// STEERING RESPONSE and TRIGGER RESPONSE (pad_response_core.h), without the game: the stick and the triggers are put through
// the same steps as the game's vehicle control, with the game's dead zones and powers and with ours. Exit 0 = passed.
#include <cmath>
#include <cstdint>
#include <cstdio>

#include "pad_response_core.h"

using namespace mc::pad_response;

namespace {

int failures = 0;
void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

// sub_8260C5C8.
float Zone(float v, float zone) {
    if (v > zone) return (v - zone) / (1.0f - zone);
    if (v < -zone) return (v + zone) / (1.0f - zone);
    return 0.0f;
}

constexpr double kGameZone = 0.1, kGamePower = 3.0;

// What the control makes of a pad's left stick X (-32768 .. 32767): the game's byte, its value, both dead zones, the power.
float Steer(const Settings& s, int lx) {
    const int byte = (lx >> 8) + 128;
    float v = float((double(byte) - 127.5) / 127.5);
    const double first = ReadZone(s, Input::kSteering, kGameZone);
    if (first > 0) v = Zone(v, float(first));
    v = Zone(v, float(LaterZone(s, Input::kSteering, kGameZone)));
    return float(std::copysign(std::pow(std::fabs(v), Power(s, Input::kSteering, kGamePower)), v));
}
float Pedal(const Settings& s, Input input, int raw) {
    float v = float(raw) / 255.0f;
    const double first = ReadZone(s, input, kGameZone);
    if (first > 0) v = Zone(v, float(first));
    v = Zone(v, float(LaterZone(s, input, kGameZone)));
    return float(std::pow(v, Power(s, input, kGamePower)));
}

bool Near(float a, float b, float within) { return std::fabs(a - b) <= within; }

void Words() {
    Check(SteeringFrom("original") == Steering::kOriginal && SteeringFrom("smooth") == Steering::kSmooth &&
              SteeringFrom("linear") == Steering::kLinear && SteeringFrom("") == Steering::kOriginal &&
              SteeringFrom("LINEAR ") == Steering::kOriginal, "steering words");
    Check(TriggerFrom("linear") == Trigger::kLinear && TriggerFrom("original") == Trigger::kOriginal &&
              TriggerFrom("smooth") == Trigger::kOriginal, "trigger words");
}

void Sites() {
    const uint32_t reads[] = {0x822A2CC8, 0x822A2CD8, 0x822A2F74}, zones[] = {0x822A2CE8, 0x822A2CF8, 0x822A2FCC},
                   curves[] = {0x822A2E80, 0x822A2EA4, 0x822A2FF4};
    const Input order[] = {Input::kBrake, Input::kGas, Input::kSteering};
    for (int i = 0; i < 3; ++i)
        Check(ReadSite(reads[i]) == order[i] && ZoneSite(zones[i]) == order[i] && CurveSite(curves[i]) == order[i], "the game's calls");
    // The control's other calls: the handbrake's and the weight shift's reads and dead zones.
    for (uint32_t other : {0x822A2F0Cu, 0x822A30E0u, 0x822A30F8u, 0x822A317Cu, 0x822A3194u, 0x822A31D8u, 0u})
        Check(ReadSite(other) == Input::kNone && ZoneSite(other) == Input::kNone && CurveSite(other) == Input::kNone, "another call");
}

void Original() {
    const Settings original{};
    for (const Input input : {Input::kNone, Input::kSteering, Input::kBrake, Input::kGas})
        for (const double game : {0.0, 0.05, 0.1, 0.33, 1.0, 1.5, 3.0})
            Check(ReadZone(original, input, game) == game && LaterZone(original, input, game) == game &&
                      Power(original, input, game) == game, "ORIGINAL hands the game's own numbers back");
    // One row on ORIGINAL leaves its input alone whatever the other says.
    const Settings triggers{Steering::kOriginal, Trigger::kLinear}, stick{Steering::kLinear, Trigger::kOriginal};
    Check(Power(triggers, Input::kSteering, 3.0) == 3.0 && LaterZone(triggers, Input::kSteering, 0.1) == 0.1, "triggers alone");
    Check(Power(stick, Input::kGas, 3.0) == 3.0 && LaterZone(stick, Input::kBrake, 0.1) == 0.1, "stick alone");
    // The model of the game's own path is the measured one: ((|stick| - 0.19) / 0.81)^3.
    Check(Near(Steer(original, 16384), 0.061f, 0.005f), "original, half stick: about 6%");
    Check(Near(Steer(original, 24576), 0.34f, 0.015f), "original, three quarters: about a third");
    Check(Steer(original, 6000) == 0.0f, "original, inside the game's dead zone");
}

void Sticks() {
    const Settings linear{Steering::kLinear, Trigger::kOriginal}, smooth{Steering::kSmooth, Trigger::kOriginal};
    for (const Settings& s : {linear, smooth}) {
        Check(Steer(s, 0) == 0.0f, "a centred stick steers nothing");
        Check(Steer(s, 1000) == 0.0f && Steer(s, -1000) == 0.0f, "nor does one that rests 3% off centre");
        Check(Steer(s, 2048) > 0.0f && Steer(s, -2048) < 0.0f, "one pushed a sixteenth of the way does");
        Check(Near(Steer(s, 32767), 1.0f, 1e-6f) && Near(Steer(s, -32768), -1.0f, 1e-6f), "full lock both ways");
        float last = Steer(s, -32768);
        for (int lx = -32768 + 256; lx <= 32767; lx += 256) {
            const float now = Steer(s, lx);
            Check(now >= last, "monotone");
            Check(now - last < 0.017f, "no jump between two of the game's steps");
            last = now;
        }
        for (int lx = 512; lx <= 32256; lx += 256)
            Check(Near(Steer(s, lx), -Steer(s, -lx), 0.017f), "both signs, within one step");
    }
    for (const int lx : {3277, 8192, 16384, 24576, 30000, -3277, -8192, -16384, -24576, -30000}) {
        const float stick = Zone(float(lx) / 32767.0f, float(kStickRestZone));
        Check(Near(Steer(linear, lx), stick, 0.009f), "linear: the target is the stick past its rest");
        Check(Near(Steer(smooth, lx), std::copysign(stick * stick, stick), 0.012f), "smooth: the stick squared");
    }
    // A vehicle whose own power is gentler than SMOOTH's keeps it.
    Check(Power(smooth, Input::kSteering, 1.5) == 1.5 && Power(linear, Input::kSteering, 1.5) == 1.0, "never steeper than the game");
}

void Triggers() {
    const Settings linear{Steering::kOriginal, Trigger::kLinear};
    for (const Input input : {Input::kGas, Input::kBrake}) {
        float last = 0.0f;
        for (int raw = 0; raw <= 255; ++raw) {
            const float now = Pedal(linear, input, raw);
            Check(Near(now, Zone(float(raw) / 255.0f, float(kTriggerRestZone)), 1e-6f), "linear: the pedal is the trigger past its rest");
            Check(now >= last && now - last < 0.005f, "monotone, no jump");
            last = now;
        }
        Check(Pedal(linear, input, 7) == 0.0f && Pedal(linear, input, 13) > 0.0f && last == 1.0f, "a trigger at rest, a touch, all the way");
        Check(Pedal(Settings{}, input, 48) == 0.0f, "original: a fifth of the trigger does nothing");
    }
}

void When() {
    const Settings chosen{Steering::kLinear, Trigger::kLinear};
    const auto is = [](const Settings& s, Steering steering, Trigger trigger) { return s.steering == steering && s.trigger == trigger; };
    Check(is(Resolve(chosen, {.player = true}), Steering::kLinear, Trigger::kLinear), "the player's pad in the car");
    Check(is(Resolve(chosen, {.player = true, .wheel_pedals = true}), Steering::kLinear, Trigger::kOriginal), "a wheel's pedals");
    Check(is(Resolve(chosen, {}), Steering::kOriginal, Trigger::kOriginal), "another car's control");
    Check(is(Resolve(chosen, {.player = true, .wheel = true}), Steering::kOriginal, Trigger::kOriginal), "a wheel");
    Check(is(Resolve(chosen, {.player = true, .replay = true}), Steering::kOriginal, Trigger::kOriginal), "a replay playing");
    Check(is(Resolve(chosen, {.player = true, .keyboard_steers = true}), Steering::kOriginal, Trigger::kLinear), "the steering keys");
}

}  // namespace

int main() {
    Words();
    Sites();
    Original();
    Sticks();
    Triggers();
    When();
    std::printf(failures ? "pad_response_test: %d failures\n" : "pad_response_test: passed\n", failures);
    return failures ? 1 : 0;
}
