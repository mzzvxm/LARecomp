// Vinyl Editor and colour-picker analog input scaling: see livery_input.h for the rule and the game
// functions involved.

#include "livery_input.h"
#include "hooks.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <rex/ppc/context.h>
#include <rex/ppc/hook.h>
#include <rex/ppc/recompiled_code.h>

#include <array>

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

mcla::livery::PickerClock g_picker;
uint32_t g_picker_garage = 0;
uint32_t g_picker_slot = 0;
uint32_t g_ui_frame = 0;

struct LayerFieldState {
    uint32_t layer = 0;
    uint32_t attr = 0;
    uint32_t axis = 0;
    uint32_t group = 0;
    uint32_t stamp = 0;
    mcla::livery::TickClock clock;
};

std::array<LayerFieldState, 32> g_layer_fields;
uint32_t g_layer_stamp = 0;

bool IsContinuousCaller(bool saturation, uint32_t caller) {
    if (saturation) return caller == kPickerSaturationCaller;
    return caller == kPickerBrightnessCallerA || caller == kPickerBrightnessCallerB;
}

void ResetPickerAll() {
    g_picker.ResetAll();
    g_picker_garage = 0;
    g_picker_slot = 0;
}

float GuestFrameDt() {
    auto* base = larecomp::guest::Membase();
    if (!base) return mcla::livery::kConsoleStepS;
    return ReadGuestF32(base, kGuestFrameDelta);
}

LayerFieldState& LayerField(uint32_t layer, uint32_t attr, uint32_t axis, uint32_t group) {
    if (++g_layer_stamp == 0) ++g_layer_stamp;
    LayerFieldState* free_slot = nullptr;
    LayerFieldState* oldest = &g_layer_fields[0];
    for (LayerFieldState& state : g_layer_fields) {
        if (state.layer == 0) {
            if (!free_slot) free_slot = &state;
            continue;
        }
        if (state.layer == layer && state.attr == attr && state.axis == axis &&
            state.group == group) {
            state.stamp = g_layer_stamp;
            return state;
        }
        if (state.stamp < oldest->stamp) oldest = &state;
    }
    LayerFieldState& state = free_slot ? *free_slot : *oldest;
    state = LayerFieldState{};
    state.layer = layer;
    state.attr = attr;
    state.axis = axis;
    state.group = group;
    state.stamp = g_layer_stamp;
    return state;
}

void ApplyLayerDelta(PPCRegister& delta, uint32_t layer, uint32_t attr, uint32_t axis,
                     uint32_t group) {
    delta.f64 = mcla::livery::LayerStepDelta(static_cast<float>(delta.f64), GuestFrameDt(),
                                             LayerField(layer, attr, axis, group).clock);
}

}  // namespace

// StartEditingLayer (case 60 of sub_826AB520) calls sub_82699798. Reset the sub-tick time
// leftovers for a new editor session.
REX_EXTERN(__imp__rex_sub_82699798);
extern "C" REX_FUNC(rex_sub_82699798) {
    mcla::livery::ResetLayerClocks();
    __imp__rex_sub_82699798(ctx, base);
}

void MCLALiveryLayerStep(PPCRegister& f13, PPCRegister& r31, PPCRegister& r30,
                         PPCRegister& r26, PPCRegister& r28) {
    auto* base = larecomp::guest::Membase();
    if (!base) return;
    const uint32_t attr = ReadGuestU32(base, r30.u32);
    if (attr != 1 && attr != 2 && attr != 6) return;
    ApplyLayerDelta(f13, r31.u32, attr, r26.u32 & 0xFF, r28.u32 & 0xFF);
}

void MCLALiveryLayerRotate(PPCRegister& f31, PPCRegister& r31) {
    ApplyLayerDelta(f31, r31.u32, 3, 0, 0);
}

namespace mcla::livery {

void ResetLayerClocks() {
    g_layer_fields = {};
    g_layer_stamp = 0;
}

void ResetPickerSteps() {
    ResetPickerAll();
}

void BeginUiFrame() {
    if (++g_ui_frame == 0) ++g_ui_frame;
    g_picker.BeginFrame(g_ui_frame);
}

int ScalePickerStep(bool saturation, uint32_t caller, uint32_t garage, uint32_t slot, int delta,
                    bool* continuous) {
    if (!IsContinuousCaller(saturation, caller)) {
        ResetPickerAll();
        if (continuous) *continuous = false;
        return delta;
    }
    if (continuous) *continuous = true;
    if (delta == 0) return 0;
    if (g_picker_garage != garage || g_picker_slot != slot) {
        ResetPickerAll();
        g_picker_garage = garage;
        g_picker_slot = slot;
    }
    auto* base = larecomp::guest::Membase();
    if (!base) return delta;
    const float dt = ReadGuestF32(base, kGuestFrameDelta);
    return g_picker.Steps(saturation, dt, delta > 0 ? 1 : -1);
}

}  // namespace mcla::livery

#else  // REXGLUE_HAS_XEO3_TARGET

void MCLALiveryLayerStep(PPCRegister& f13, PPCRegister& r31, PPCRegister& r30,
                         PPCRegister& r26, PPCRegister& r28) {}
void MCLALiveryLayerRotate(PPCRegister& f31, PPCRegister& r31) {}

namespace mcla::livery {
void ResetLayerClocks() {}
void ResetPickerSteps() {}
void BeginUiFrame() {}
int ScalePickerStep(bool, uint32_t, uint32_t, uint32_t, int delta, bool*) { return delta; }
}  // namespace mcla::livery

#endif  // REXGLUE_HAS_XEO3_TARGET
