// Vinyl Editor and colour-picker analog input scaling: see livery_input.h for the rule and the game
// functions involved.

#include "livery_input.h"
#include "hooks.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <rex/ppc/context.h>
#include <rex/ppc/hook.h>
#include <rex/ppc/recompiled_code.h>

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

}  // namespace

// StartEditingLayer (case 60 of sub_826AB520) calls sub_82699798. Reset the sub-tick time
// leftovers for a new editor session.
REX_EXTERN(__imp__rex_sub_82699798);
extern "C" REX_FUNC(rex_sub_82699798) {
    mcla::livery::ResetLayerClocks();
    __imp__rex_sub_82699798(ctx, base);
}

void MCLALiveryLayerStep(PPCRegister& f13, PPCRegister& r31, PPCRegister& r30,
                         PPCRegister& r26, PPCRegister& r28, PPCRegister& r27,
                         PPCRegister& r9) {
    auto* base = larecomp::guest::Membase();
    if (!base) return;
    // Generated sub_8269D198: r30 = garage + 57696 (selected vinyl surface/group),
    // r27 + r9 = garage + 57708 (editing attribute, set by sub_826A6630).
    const uint32_t surface = ReadGuestU32(base, r30.u32);
    const uint32_t attribute = ReadGuestU32(base, r27.u32 + r9.u32);
    int ticks = 0;
    if (!mcla::livery::RouteLayerStep(r31.u32, r26.u32 & 0xFF, r28.u32 & 0xFF, surface,
                                      attribute, GuestFrameDt(), &ticks)) {
        return;
    }
    f13.f64 = mcla::livery::ApplyLayerTicks(static_cast<float>(f13.f64), ticks);
}

void MCLALiveryLayerRotate(PPCRegister& f31, PPCRegister& r31) {
    const int ticks = mcla::livery::RouteLayerRotate(r31.u32, GuestFrameDt());
    f31.f64 = mcla::livery::ApplyLayerTicks(static_cast<float>(f31.f64), ticks);
}

namespace mcla::livery {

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
                         PPCRegister& r26, PPCRegister& r28, PPCRegister& r27,
                         PPCRegister& r9) {}
void MCLALiveryLayerRotate(PPCRegister& f31, PPCRegister& r31) {}

namespace mcla::livery {
void ResetPickerSteps() {}
void BeginUiFrame() {}
int ScalePickerStep(bool, uint32_t, uint32_t, uint32_t, int delta, bool*) { return delta; }
}  // namespace mcla::livery

#endif  // REXGLUE_HAS_XEO3_TARGET
