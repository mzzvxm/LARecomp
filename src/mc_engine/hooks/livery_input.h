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
// A 30 Hz console update is 1/30 s. TickClock accumulates real frame time (clamped to 100 ms, three
// console updates; an invalid frame time adds nothing) and returns the whole 1/30 s ticks that have
// passed. Each layer step (and each picker integer step) is applied unscaled once per whole tick
// through the game's own store, so at 30 FPS every frame is the console step, and at 60/120/144/240
// FPS the stored half-float sequence matches the console's one-truncating-store-per-tick sequence at
// every tick boundary (including its flush of magnitudes below 2^-14 to zero). Below 30 FPS several
// ticks are due in one frame: LayerStepDelta applies `step * ticks` in one store, skipping the
// intermediate console stores; livery_input_test.cpp measures the difference against repeated
// console truncation (up to 20 half ULP after 1 s in the 15/10 FPS matrix, most cases fewer; a
// truncation step landing on a binade boundary is visible). The leftover is time below one tick,
// never a half-float value, so it cannot carry movement into another layer or tab; it is reset
// when the editor session starts.
//
// Standard library only; livery_input_test.cpp checks the rule without the game.

#include <array>
#include <cmath>
#include <cstdint>

namespace mcla::livery {

constexpr float kConsoleStepS = 1.0f / 30.0f;
// A long frame is worth at most this much time: 100 ms = three console updates.
constexpr float kMaxStepS = 0.1f;

// Fractional time accumulator for the console's 30 Hz ticks. Invalid frame times (zero, negative,
// NaN, and infinity handled as the 100 ms ceiling) add no time; +infinity clamps to kMaxStepS.
struct TickClock {
    float pending = 0.0f;  // seconds below one console tick

    int Ticks(float dt_s) {
        if (!(dt_s > 0.0f)) return 0;  // zero, negative and NaN add nothing
        const float step = dt_s > kMaxStepS ? kMaxStepS : dt_s;
        const float total = pending + step;
        int ticks = static_cast<int>(total / kConsoleStepS + 1e-4f);
        if (ticks <= 0) {
            pending = total;
            return 0;
        }
        if (ticks > 3) ticks = 3;  // the clamp allows at most three console updates
        pending = total - static_cast<float>(ticks) * kConsoleStepS;
        if (!(pending > 0.0f)) pending = 0.0f;
        return ticks;
    }

    void Reset() { pending = 0.0f; }
};

// Unscaled console step multiplied by the whole ticks due on this update. One tick returns the
// original delta bit-for-bit; invalid frame times (zero ticks) return zero.
inline float LayerStepDelta(float delta, float dt_s, TickClock& clock) {
    const int ticks = clock.Ticks(dt_s);
    if (ticks <= 0) return 0.0f;
    return ticks == 1 ? delta : delta * static_cast<float>(ticks);
}

struct LayerFieldState {
    uint32_t layer = 0;
    uint32_t attr = 0;
    uint32_t axis = 0;
    uint32_t group = 0;
    uint32_t stamp = 0;
    TickClock clock;
};

// Per-layer-field clock bank. The key includes the editing attribute (1 position, 2 scale, 3
// rotation, 6 skew) so tabs never share a clock; the surface/group id is not part of the clock key.
class LayerClockBank {
public:
    int Ticks(uint32_t layer, uint32_t attr, uint32_t axis, uint32_t group, float dt_s) {
        if (++stamp_ == 0) ++stamp_;
        LayerFieldState* free_slot = nullptr;
        LayerFieldState* oldest = &fields_[0];
        for (LayerFieldState& state : fields_) {
            if (state.layer == 0) {
                if (!free_slot) free_slot = &state;
                continue;
            }
            if (state.layer == layer && state.attr == attr && state.axis == axis &&
                state.group == group) {
                state.stamp = stamp_;
                return state.clock.Ticks(dt_s);
            }
            if (state.stamp < oldest->stamp) oldest = &state;
        }
        LayerFieldState& state = free_slot ? *free_slot : *oldest;
        state = LayerFieldState{};
        state.layer = layer;
        state.attr = attr;
        state.axis = axis;
        state.group = group;
        state.stamp = stamp_;
        return state.clock.Ticks(dt_s);
    }

    void Reset() {
        fields_ = {};
        stamp_ = 0;
    }

private:
    std::array<LayerFieldState, 32> fields_{};
    uint32_t stamp_ = 0;
};

inline LayerClockBank& LayerClocks() {
    static LayerClockBank bank;
    return bank;
}

inline void ResetLayerClocks() {
    LayerClocks().Reset();
}

inline float ApplyLayerTicks(float delta, int ticks) {
    if (ticks <= 0) return 0.0f;
    return ticks == 1 ? delta : delta * static_cast<float>(ticks);
}

// Production layer-step routing. `attribute` is the editing attribute at garage+57708 (read from
// the generated attribute fetch); `surface` is the vinyl group id at garage+57696. Only the
// attribute selects and keys the clock; the surface id must not stand in for it.
inline bool RouteLayerStep(uint32_t layer, uint32_t axis, uint32_t group_flag, uint32_t surface,
                           uint32_t attribute, float dt_s, int* ticks) {
    (void)surface;
    if (attribute != 1 && attribute != 2 && attribute != 6) return false;
    *ticks = LayerClocks().Ticks(layer, attribute, axis, group_flag, dt_s);
    return true;
}

inline int RouteLayerRotate(uint32_t field_address, float dt_s) {
    return LayerClocks().Ticks(field_address, 3, 0, 0, dt_s);
}

// Saturation and brightness share one time clock per channel. ResetAll clears both on picker entry,
// a button/control change or a key change. A channel that misses a UI update starts fresh at the
// next one; a diagonal hold (both channels in the same update) keeps both time fractions. A
// direction change drops the sub-tick remainder.
struct PickerChannel {
    TickClock clock;
    int direction = 0;
    void Reset() {
        clock.Reset();
        direction = 0;
    }
};

struct PickerClock {
    PickerChannel saturation;
    PickerChannel brightness;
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
        if (frame == 0 || dir == 0) return 0;
        PickerChannel& own = saturation_channel ? saturation : brightness;
        uint32_t& own_frame = saturation_channel ? saturation_frame : brightness_frame;
        own_frame = frame;
        if (own.direction != dir) {
            own.direction = dir;
            own.clock.Reset();
        }
        return own.clock.Ticks(dt_s) * dir;
    }
};

// Game-side entry points (livery_input.cpp); the host test only checks the rules above.
void ResetPickerSteps();
void BeginUiFrame();
int ScalePickerStep(bool saturation, uint32_t caller, uint32_t garage, uint32_t slot, int delta,
                    bool* continuous);

}  // namespace mcla::livery
