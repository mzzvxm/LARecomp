// Controller vibration on or off.
//
// The game has no vibration setting (on the console it was the system's). It sets a
// pad's rumble in one place: sub_8275CB88(user, &{left, right}), called from the per-pad
// update (sub_82614D30) whenever a pad's rumble changed, copies the two 16-bit motor
// speeds to the stack and calls XamInputSetState(user, 0, speeds) at 0x8275CC34, the only
// call of it in the image. The SDK hands that to InputSystem::SetState, which sets every
// device of the user: SDL_RumbleGamepad for an SDL pad, XInputSetState for an XInput one.
// The game asks only when the rumble changes, so a motor keeps running until it says stop.
//
// With controller_vibration off the hook in front of that call zeroes the speeds: the
// drivers get a stop where the game asked for a rumble, and the game is told it worked.
// The same while the window is in the background. A motor that is already running when
// the option goes off or the focus goes has nothing to stop it until the game asks again,
// so the per-frame tick sends the stop itself, and on the way back the level the game
// last asked for (vibration_focus_core.h).

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "settings/larecomp_settings.h"
#include <rex/xam/input.h>
#include <rex/hid/input_system.h>
#include <rex/ppc/context.h>
#include <rex/kernel/title_runtime.h>
#include <chrono>
#include <cstdint>
#include <cstring>

#include "hooks.h"
#include "hooks_internal.h"
#include "larecomp_log.h"
#include "larecomp_guest.h"
#include "../sdk_access.h"
#include "exit_fast.h"
#include "mc_engine/input/pad_motors_stop.h"
#include "mc_engine/input/pad_diagnostics.h"
#include "mc_engine/input/vibration_focus_core.h"

namespace {

larecomp::vibration::FocusGate g_gate;

void Send(rex::hid::IInputSystem* input, uint32_t user, uint32_t level) {
    const rex::hid::PadVibration motors{uint16_t(level >> 16), uint16_t(level & 0xFFFFu)};
    if (const auto result = input->SetVibration(user, motors); !result) {
        LARECOMP_APP_DEBUG("[Vibration] user {}: the input layer answered {}", user, result.error().message);
    }
}

}  // namespace

// 0x8275CC34 in sub_8275CB88: the `bl XamInputSetState`. r3 = the user, r5 = the speeds on the
// stack (two big-endian 16-bit values, left first).
void Hook_VibrationSet(PPCRegister& r3, PPCRegister& r5) {
    larecomp::pad_diagnostics::counters.RumbleRequest(r3.u32);
    uint8_t* base = larecomp::guest::Membase();
    if (!base || r5.u32 == 0) return;
    const uint32_t asked = ReadGuestU32(base, r5.u32);
    if (asked != 0) {
        // The first rumble: from here on the ways out that skip the input system's teardown stop the motors themselves.
        static const bool armed = [] {
            larecomp::pad_motors::Arm();
            return larecomp::exitfast::AddFlush("pad motors", &larecomp::pad_motors::Now);
        }();
        (void)armed;
    }
    if (g_gate.GameAsks(r3.u32, asked, larecomp::settings::controller_vibration.Get()) != asked) {
        std::memset(base + r5.u32, 0, 4);  // the gate only ever answers the game's level or silence
    }
}

// What the drivers were last told to run for `user`: the two motor speeds in one word, left
// in the high half (0 when the option is off or the window is in the background). The Xbox trigger
// rumble (impulse_triggers.cpp) sets the whole pad's state in one call and passes these along so
// the motors the game asked for keep running. Any thread.
uint32_t VibrationDriven(uint32_t user) { return g_gate.Driven(user); }

// How often the window has come back to the front. Any thread.
uint32_t VibrationReturns() { return g_gate.Returns(); }

// The window gained or lost the focus. UI thread.
void VibrationFocus(bool focused) { g_gate.SetFocus(focused); }

// The game is closing: the motors off for good, while the input system still stands.
void StopVibration() {
    if (auto* input = larecomp::sdk::Input()) {
        g_gate.Stop([input](uint32_t user, uint32_t level) { Send(input, user, level); });
    }
}

// Per frame, on the game's thread (Patch_DeltaTimePre).
void TickVibration() {
    auto* input = larecomp::sdk::Input();
    if (!input) return;
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    g_gate.Tick(now, larecomp::settings::controller_vibration.Get(),
                [input](uint32_t user, uint32_t level) { Send(input, user, level); });
}
#endif  // REXGLUE_HAS_XEO3_TARGET
