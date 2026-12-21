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
// Layer attributes additionally pass through a truncating half-float store (`sub_8213E850`), so a
// scaled step below the field's half ULP is lost. Keep the fractional movement per attribute in
// float before that store (`LayerResidual`): the game still adds the scaled step and clamps, and
// the residual carries what the half store truncates, so movement per second stays the console
// rate at every deflection, field magnitude and direction.
//
// Standard library only; livery_input_test.cpp checks the rule without the game.

#include <bit>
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

// Exact storage used by sub_8213E850: float -> half with the mantissa truncated toward zero.
inline uint16_t HalfFloatTruncate(float value) {
    const uint32_t bits = std::bit_cast<uint32_t>(value);
    const uint16_t sign = static_cast<uint16_t>((bits >> 16) & 0x8000u);
    const int exponent = static_cast<int>((bits >> 23) & 0xFFu) - 127 + 15;
    uint32_t mantissa = bits & 0x7FFFFFu;
    if (exponent <= 0) {
        if (exponent < -10) return sign;
        mantissa |= 0x800000u;
        const int shift = 14 - exponent;
        return static_cast<uint16_t>(sign | (mantissa >> shift));
    }
    if (exponent >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
    return static_cast<uint16_t>(sign | (static_cast<uint16_t>(exponent) << 10) |
                                 (mantissa >> 13));
}

inline float HalfFloatValue(uint16_t half) {
    const uint32_t sign = static_cast<uint32_t>(half & 0x8000u) << 16;
    const uint32_t exponent = (half >> 10) & 0x1Fu;
    const uint32_t mantissa = half & 0x3FFu;
    if (exponent == 0) {
        if (mantissa == 0) return std::bit_cast<float>(sign);
        const float value = std::ldexp(static_cast<float>(mantissa), -24);
        return (half & 0x8000u) ? -value : value;
    }
    if (exponent == 31) return std::bit_cast<float>(sign | 0x7F800000u | (mantissa << 13));
    return std::bit_cast<float>(sign | ((exponent + 112) << 23) | (mantissa << 13));
}

// Fractional movement of one layer attribute across the game's truncating half-float store.
// `actual` is the half currently in the layer field, `requested` is the caller's clamped
// stored + scaled delta, and `scaled_delta` is the frame-scaled step before those clamps.
// Returns the float to hand to the store; Observe() records the bits the store really wrote.
struct LayerResidual {
    float ideal = 0.0f;
    uint16_t stored = 0;
    bool valid = false;

    float Accumulate(uint16_t actual, float requested, float scaled_delta) {
        const float current = HalfFloatValue(actual);
        if (!valid || stored != actual) {
            valid = true;
            stored = actual;
            ideal = current;
        }
        if (requested != current + scaled_delta) {
            ideal = requested;  // caller clamped or wrapped: follow the game value
        } else {
            ideal += scaled_delta;
        }
        stored = HalfFloatTruncate(ideal);
        return ideal;
    }

    void Observe(uint16_t actual) {
        if (HalfFloatTruncate(ideal) != actual) valid = false;
        stored = actual;
    }

    void Reset() { valid = false; }
};

// Frame-scaled layer step before the game adds it and stores the half: zero on an invalid frame
// time (zero, negative or NaN), unchanged at the console's 1/30 s, multiplied otherwise.
inline float LayerScaledStep(float delta, float dt_s) {
    const float scale = AnalogFrameScale(dt_s);
    if (!(scale > 0.0f)) return 0.0f;
    return scale == 1.0f ? delta : static_cast<float>(delta * scale);
}

// Saturation and brightness accumulators share a picker session. ResetAll clears both on picker
// entry, a button/control change or a key change. A channel that misses a UI update starts fresh
// at the next one; a diagonal hold (both channels in the same update) keeps both fractions.
struct PickerClock {
    StepAccumulator saturation;
    StepAccumulator brightness;
    uint32_t saturation_frame = 0;
    uint32_t brightness_frame = 0;
    uint32_t frame = 0;

    void ResetAll() {
        saturation.Reset();
        brightness.Reset();
        saturation_frame = brightness_frame = 0;
    }

    void BeginFrame(uint32_t current) {
        frame = current;
        if (saturation_frame != 0 && saturation_frame + 1 < current) {
            saturation.Reset();
            saturation_frame = 0;
        }
        if (brightness_frame != 0 && brightness_frame + 1 < current) {
            brightness.Reset();
            brightness_frame = 0;
        }
    }

    int Steps(bool saturation_channel, float dt_s, int dir) {
        if (frame == 0) return 0;
        StepAccumulator& own = saturation_channel ? saturation : brightness;
        uint32_t& own_frame = saturation_channel ? saturation_frame : brightness_frame;
        own_frame = frame;
        return own.Steps(dt_s, dir);
    }
};

// Game-side entry points (livery_input.cpp); the host test only checks the rule above.
void ResetPickerSteps();
void BeginUiFrame();
int ScalePickerStep(bool saturation, uint32_t caller, uint32_t garage, uint32_t slot, int delta,
                    bool* continuous);

}  // namespace mcla::livery
