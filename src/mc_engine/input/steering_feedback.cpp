#include "steering_feedback.h"

#ifdef STEERING_FEEDBACK_HOST_TEST
#include <cstring>
struct PPCRegister { uint32_t u32 = 0; double f64 = 0; };
static uint8_t* test_base = nullptr;
static uint8_t* GuestBase() { return test_base; }
static float ReadGuestF32(uint8_t* base, uint32_t address) {
    const uint32_t bits = (uint32_t(base[address]) << 24) | (uint32_t(base[address + 1]) << 16) |
                          (uint32_t(base[address + 2]) << 8) | base[address + 3];
    float value; std::memcpy(&value, &bits, sizeof value); return value;
}
static uint32_t ReadGuestU32(uint8_t* base, uint32_t address) {
    return (uint32_t(base[address]) << 24) | (uint32_t(base[address + 1]) << 16) |
           (uint32_t(base[address + 2]) << 8) | base[address + 3];
}
#else
#include <rex/ppc/context.h>
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include "mc_engine/hooks/hooks_internal.h"
#include "settings/larecomp_app_settings.h"
#include "steering_trace.h"
static uint8_t* GuestBase() {
    auto* runtime = REX_RUNTIME();
    return runtime ? runtime->GetMembase().GetBase() : nullptr;
}
#endif
#endif

#if defined(STEERING_FEEDBACK_HOST_TEST) || !defined(REXGLUE_HAS_XEO3_TARGET)
namespace { thread_local mc::steering_feedback::State state; }

// Called just after the session check, before the local control update.
void SteeringFeedbackBegin(PPCRegister& r31, PPCRegister& r3) {
    auto* base = GuestBase();
    const uint32_t control = r31.u32;
    if (base && control && ReadGuestU32(base, control + 96) != 0) return;
    const bool enabled =
#ifdef STEERING_FEEDBACK_HOST_TEST
        true;
#else
        larecomp::settings::steering_precision.Get();
#endif
    state.Begin(control, enabled && base && control && (r3.u32 & 255),
                base && control ? ReadGuestF32(base, control + 24) : 0);
}

// The encoder still writes the decoded byte to the control and vehicle.
void SteeringFeedbackSave(PPCRegister& r31) {
    auto* base = GuestBase();
    if (base && r31.u32) state.Save(r31.u32, ReadGuestF32(base, r31.u32 + 24));
}
void SteeringFeedbackEncoded(PPCRegister& r31) {
    auto* base = GuestBase();
    if (base && r31.u32) {
        const float decoded = ReadGuestF32(base, r31.u32 + 24);
        state.Encoded(r31.u32, decoded);
#ifndef STEERING_FEEDBACK_HOST_TEST
        if (mc::steering_trace::gate.Enabled())
            mc::steering_trace::Accumulator(state.Ramp(r31.u32, decoded));
#endif
    }
}
// Substitute both ramp loads, without changing the control field seen by physics.
void SteeringFeedbackRamp(PPCRegister& r31, PPCRegister& value) {
    value.f64 = state.Ramp(r31.u32, value.f64);
#ifndef STEERING_FEEDBACK_HOST_TEST
    if (mc::steering_trace::gate.Enabled()) mc::steering_trace::RampLoaded(value.f64);
#endif
}
#else
void SteeringFeedbackBegin(PPCRegister&, PPCRegister&) {}
void SteeringFeedbackSave(PPCRegister&) {}
void SteeringFeedbackEncoded(PPCRegister&) {}
void SteeringFeedbackRamp(PPCRegister&, PPCRegister&) {}
#endif
