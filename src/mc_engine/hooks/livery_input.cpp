// Vinyl Editor and colour-picker analog input scaling: see livery_input.h for the rule and the game
// functions involved.

#include "livery_input.h"
#include "hooks.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include "hooks_internal.h"
#include "larecomp_guest.h"

namespace {

// The colour picker's continuous command is case 157 of sub_826AB520. It calls ChangeSaturation
// (sub_826A4088) from 0x826AC08C and ChangeBrightness (sub_826A43D0) from 0x826AC0B4 / 0x826AC0F0.
// The same functions called from the menu's button actions (cases 45/46, at other return addresses)
// already run at the console's pace through ui_input_repeat_30hz and must not be scaled again.
constexpr uint32_t kPickerSaturationCaller = 0x826AC08C;
constexpr uint32_t kPickerBrightnessCallerA = 0x826AC0B4;
constexpr uint32_t kPickerBrightnessCallerB = 0x826AC0F0;

struct PickerState {
    mcla::livery::StepAccumulator accumulator;
    uint32_t garage = 0;
    uint32_t slot = 0;
};

PickerState g_saturation;
PickerState g_brightness;

PickerState& Picker(bool saturation) { return saturation ? g_saturation : g_brightness; }

bool IsContinuousCaller(bool saturation, uint32_t caller) {
    if (saturation) return caller == kPickerSaturationCaller;
    return caller == kPickerBrightnessCallerA || caller == kPickerBrightnessCallerB;
}

void ResetPicker(PickerState& state) {
    state.accumulator.Reset();
    state.garage = 0;
    state.slot = 0;
}

float GuestFrameScale() {
    auto* base = larecomp::guest::Membase();
    if (!base) return 1.0f;
    return mcla::livery::AnalogFrameScale(ReadGuestF32(base, kGuestFrameDelta));
}

void ScaleLayerDelta(PPCRegister& delta) {
    const float scale = GuestFrameScale();
    if (!(scale > 0.0f) || scale == 1.0f) return;
    delta.f64 = static_cast<float>(delta.f64 * scale);
}

}  // namespace

void MCLALiveryLayerStep(PPCRegister& f13) { ScaleLayerDelta(f13); }

void MCLALiveryLayerRotate(PPCRegister& f31) { ScaleLayerDelta(f31); }

namespace mcla::livery {

void ResetPickerSteps() {
    ResetPicker(g_saturation);
    ResetPicker(g_brightness);
}

int ScalePickerStep(bool saturation, uint32_t caller, uint32_t garage, uint32_t slot, int delta,
                    bool* continuous) {
    PickerState& state = Picker(saturation);
    if (!IsContinuousCaller(saturation, caller)) {
        ResetPicker(state);
        if (continuous) *continuous = false;
        return delta;
    }
    if (continuous) *continuous = true;
    if (delta == 0) return 0;
    if (state.garage != garage || state.slot != slot) {
        state.garage = garage;
        state.slot = slot;
        state.accumulator.Reset();
    }
    auto* base = larecomp::guest::Membase();
    if (!base) return delta;
    const float dt = ReadGuestF32(base, kGuestFrameDelta);
    return state.accumulator.Steps(dt, delta > 0 ? 1 : -1);
}

}  // namespace mcla::livery

#else  // REXGLUE_HAS_XEO3_TARGET

void MCLALiveryLayerStep(PPCRegister& f13) {}
void MCLALiveryLayerRotate(PPCRegister& f31) {}

namespace mcla::livery {
void ResetPickerSteps() {}
int ScalePickerStep(bool, uint32_t, uint32_t, uint32_t, int delta, bool*) { return delta; }
}  // namespace mcla::livery

#endif  // REXGLUE_HAS_XEO3_TARGET
