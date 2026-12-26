#pragma once
//
// STEERING RESPONSE and TRIGGER RESPONSE: what the game's own dead zones and curves are replaced with (input/pad_response.cpp).
// Pure: pad_response_test.cpp compiles it alone.
//
// The vehicle's control update (sub_822A2988) reads the stick and each trigger as an action value, takes a dead zone off it
// (sub_8260C5C8) inside that read and again after it, and raises what is left to a power (sub_823DC480). Each of those calls is
// known by the address it returns to.
//
#include <algorithm>
#include <cstdint>
#include <string_view>

namespace mc::pad_response {

enum class Steering { kOriginal, kSmooth, kLinear };
enum class Trigger { kOriginal, kLinear };
enum class Input { kNone, kSteering, kBrake, kGas };

inline Steering SteeringFrom(std::string_view word) {
    return word == "linear" ? Steering::kLinear : word == "smooth" ? Steering::kSmooth : Steering::kOriginal;
}
inline Trigger TriggerFrom(std::string_view word) { return word == "linear" ? Trigger::kLinear : Trigger::kOriginal; }

struct Settings {
    Steering steering = Steering::kOriginal;
    Trigger trigger = Trigger::kOriginal;
};

// The control being updated.
struct Facts {
    bool player = false;          // the local player's
    bool wheel = false;           // the game reads it as a wheel
    bool keyboard_steers = false; // the steering keys hold the stick's axis: their ramp counts on the game's own curve
    bool replay = false;          // a replay is playing
    bool wheel_pedals = false;    // the triggers are a wheel's pedals, already fitted to the game's own zones
};

// What applies to this update. The keyboard's throttle and brake are on or off, which a dead zone and a curve leave alone.
inline Settings Resolve(Settings chosen, const Facts& facts) {
    if (!facts.player || facts.wheel || facts.replay) return {};
    if (facts.keyboard_steers) chosen.steering = Steering::kOriginal;
    if (facts.wheel_pedals) chosen.trigger = Trigger::kOriginal;
    return chosen;
}

// The action value reads.
inline Input ReadSite(uint32_t returns_to) {
    switch (returns_to) {
        case 0x822A2F74: return Input::kSteering;
        case 0x822A2CC8: return Input::kBrake;
        case 0x822A2CD8: return Input::kGas;
        default: return Input::kNone;
    }
}
// The second dead zone, after the read.
inline Input ZoneSite(uint32_t returns_to) {
    switch (returns_to) {
        case 0x822A2FCC: return Input::kSteering;
        case 0x822A2CE8: return Input::kBrake;
        case 0x822A2CF8: return Input::kGas;
        default: return Input::kNone;
    }
}
// The power.
inline Input CurveSite(uint32_t returns_to) {
    switch (returns_to) {
        case 0x822A2FF4: return Input::kSteering;
        case 0x822A2E80: return Input::kBrake;
        case 0x822A2EA4: return Input::kGas;
        default: return Input::kNone;
    }
}

inline bool Shaped(const Settings& s, Input input) {
    if (input == Input::kSteering) return s.steering != Steering::kOriginal;
    if (input == Input::kBrake || input == Input::kGas) return s.trigger != Trigger::kOriginal;
    return false;
}

// What a stick or a trigger that nobody touches may read: a used one often comes to rest a little off its end. The rest of the
// travel is stretched, so the car still answers from nothing up to full. LEFT STICK DEAD ZONE covers a stick that needs more.
constexpr double kStickRestZone = 0.04, kTriggerRestZone = 0.03;

// The dead zone inside the read, and the one after it.
inline double ReadZone(const Settings& s, Input input, double game) {
    if (!Shaped(s, input)) return game;
    return input == Input::kSteering ? kStickRestZone : kTriggerRestZone;
}
inline double LaterZone(const Settings& s, Input input, double game) { return Shaped(s, input) ? 0.0 : game; }

// The power the value is raised to. SMOOTH keeps the middle gentle: half stick gives a quarter of the steering.
constexpr double kSmoothPower = 2.0;
inline double Power(const Settings& s, Input input, double game) {
    if (!Shaped(s, input)) return game;
    if (input == Input::kSteering && s.steering == Steering::kSmooth) return std::min(game, kSmoothPower);
    return 1.0;
}

}  // namespace mc::pad_response
