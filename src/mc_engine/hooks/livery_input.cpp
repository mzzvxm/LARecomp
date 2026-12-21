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

// The six half-float stores in sub_8269D198 (position X/Y, scale X/Y, rotation, skew).
bool IsLayerStoreCaller(uint32_t caller) {
    switch (caller) {
        case 0x8269D3DC:
        case 0x8269D448:
        case 0x8269D4C4:
        case 0x8269D530:
        case 0x8269D5B8:
        case 0x8269D624:
            return true;
        default:
            return false;
    }
}

uint16_t ReadGuestU16(const uint8_t* base, uint32_t address) {
    return static_cast<uint16_t>((uint16_t(base[address]) << 8) | base[address + 1]);
}

struct LayerStoreState {
    uint32_t address = 0;
    uint32_t stamp = 0;
    mcla::livery::LayerResidual residual;
};

std::array<LayerStoreState, 32> g_layer_stores;
uint32_t g_layer_store_stamp = 0;
float g_layer_scaled_delta = 0.0f;
bool g_layer_delta_ready = false;

LayerStoreState& LayerStore(uint32_t address) {
    if (++g_layer_store_stamp == 0) ++g_layer_store_stamp;
    LayerStoreState* free_slot = nullptr;
    LayerStoreState* oldest = &g_layer_stores[0];
    for (LayerStoreState& state : g_layer_stores) {
        if (state.address == 0) {
            if (!free_slot) free_slot = &state;
            continue;
        }
        if (state.address == address) {
            state.stamp = g_layer_store_stamp;
            return state;
        }
        if (state.stamp < oldest->stamp) oldest = &state;
    }
    LayerStoreState& state = free_slot ? *free_slot : *oldest;
    state = LayerStoreState{};
    state.address = address;
    state.stamp = g_layer_store_stamp;
    return state;
}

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
    if (scale > 0.0f && scale != 1.0f) delta.f64 = static_cast<float>(delta.f64 * scale);
    g_layer_scaled_delta = static_cast<float>(delta.f64);
    g_layer_delta_ready = true;
}

}  // namespace

REX_EXTERN(__imp__rex_sub_8213E850);
extern "C" REX_FUNC(rex_sub_8213E850) {
    auto* base = larecomp::guest::Membase();
    if (!base || !IsLayerStoreCaller(static_cast<uint32_t>(ctx.lr))) {
        __imp__rex_sub_8213E850(ctx, base);
        return;
    }
    const uint32_t address = ctx.r3.u32;
    const uint16_t actual = ReadGuestU16(base, address);
    const float requested = static_cast<float>(ctx.f1.f64);
    const float delta = g_layer_delta_ready
                            ? g_layer_scaled_delta
                            : requested - mcla::livery::HalfFloatValue(actual);
    g_layer_delta_ready = false;
    LayerStoreState& state = LayerStore(address);
    ctx.f1.f64 = state.residual.Accumulate(actual, requested, delta);
    __imp__rex_sub_8213E850(ctx, base);
    state.residual.Observe(ReadGuestU16(base, address));
}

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
