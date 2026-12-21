#pragma once
//
// Vinyl Editor and paint colour-picker analog input, held to the console's 30 Hz rate at every frame rate.
//
// The menus' mapped buttons and directional analog events already repeat at 30 Hz
// (ui_input_repeat_30hz, ui.cpp). The left stick's continuous "not resting" event is different: the
// UI input handler posts it on every update while the stick is held, and the garage commands it
// triggers apply one fixed step per call.
//
//   Vinyl Editor layer position/scale/rotate/skew:
//     sub_82223CD8 posts uinput.lAnalogNotResting every update
//       -> garage.ChangeLayerAttribute (sub_826A6680)
//       -> sub_8269D198 reads the stick and adds its delta to the layer's half-float fields.
//     The delta is f13 = f31 / curve(|f31|) at 0x8269D304 for position/scale/skew, and f31 at
//     0x8269D560 for rotation. Both are per-call values, so at 120 FPS the layer moves 4x as fast
//     as on the 30 FPS console.
//
//   Paint/vinyl/misc colour picker:
//     the same event calls garage.ChangeSaturationBrightness (case 157 of sub_826AB520), which maps
//     the stick direction to an integer +/-1 step of garage.ChangeSaturation or garage.ChangeBrightness.
//     Every update while the stick is held takes another integer step.
//
// The fix scales each per-update step by the real guest frame time in console-frame units,
// dt / (1/30 s), with a ceiling for a long frame (a hitch): the game's own 125 ms cap is larger than
// needed here, so 100 ms (three console updates) is the clamp. At the console's 1/30 s the factor is
// exactly 1 and nothing changes. For the integer colour steps a fractional accumulator emits a step
// only when a whole console update has accrued, so the slider keeps the console's 30 steps a second
// at any frame rate and does not drift.
//
// Standard library only; livery_input_test.cpp checks the rule without the game.

#include <cmath>
#include <cstdint>

namespace mcla::livery {

constexpr float kConsoleStepS = 1.0f / 30.0f;
// A long frame is worth at most this much movement: 100 ms = three console updates.
constexpr float kMaxStepS = 0.1f;
constexpr float kMaxScale = kMaxStepS / kConsoleStepS;

// Movement multiplier for one update of `dt_s` seconds: 1 at the console's 1/30 s, 0.5 at 60 FPS,
// 0.25 at 120 FPS, clamped to kMaxScale after a long frame. Zero/negative/NaN steps do nothing
// (no movement); +infinity is a long frame and takes the ceiling.
inline float AnalogFrameScale(float dt_s) {
    if (std::isnan(dt_s) || dt_s <= 0.0f) return 0.0f;
    if (!std::isfinite(dt_s)) return kMaxScale;
    const float scale = static_cast<float>(static_cast<double>(dt_s) /
                                           static_cast<double>(kConsoleStepS));
    return scale > kMaxScale ? kMaxScale : scale;
}

// Fractional step accumulator for integer controls (the colour picker's +/-1 saturation and
// brightness steps). Steps(dt, direction) returns the signed number of whole steps to apply on this
// update; the remainder carries to the next update. A direction change starts a fresh fraction so
// half a step right is not spent as half a step left. At 1/30 s it returns direction itself on every
// call, unchanged from the console.
struct StepAccumulator {
    float pending = 0.0f;
    int direction = 0;

    int Steps(float dt_s, int dir) {
        if (dir == 0) return 0;
        const float scale = AnalogFrameScale(dt_s);
        if (!(scale > 0.0f)) return 0;
        if (dir != direction) {
            direction = dir;
            pending = 0.0f;
        }
        pending += dir > 0 ? scale : -scale;
        const int whole = static_cast<int>(pending);  // truncates toward zero
        if (whole != 0) pending -= static_cast<float>(whole);
        return whole;
    }

    void Reset() {
        pending = 0.0f;
        direction = 0;
    }
};

// Game-side entry points (livery_input.cpp); the host test only checks the rule above.
void ResetPickerSteps();
int ScalePickerStep(bool saturation, uint32_t caller, uint32_t garage, uint32_t slot, int delta,
                    bool* continuous);

}  // namespace mcla::livery
