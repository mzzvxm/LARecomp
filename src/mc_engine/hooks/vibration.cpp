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
// A motor that is already running when the option goes off has nothing to stop it until
// the game asks again, so the per-frame tick sends the stop itself.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "settings/larecomp_settings.h"
#include <rex/xam/input.h>
#include <rex/hid/input_system.h>
#include <rex/ppc/context.h>
#include <rex/kernel/title_runtime.h>
#include <atomic>
#include <cstdint>
#include <cstring>

#include "hooks.h"
#include "hooks_internal.h"
#include "larecomp_log.h"
#include "larecomp_guest.h"
#include "../sdk_access.h"
#include "mc_engine/input/pad_diagnostics.h"

namespace {

constexpr uint32_t kUsers = 4;

// What each user's drivers were last told: the two motor speeds in one word, left in the high
// half. Nonzero = a motor may be running.
std::atomic<uint32_t> g_driven[kUsers];

}  // namespace

// 0x8275CC34 in sub_8275CB88: the `bl XamInputSetState`. r3 = the user, r5 = the speeds on the
// stack (two big-endian 16-bit values, left first).
void Hook_VibrationSet(PPCRegister& r3, PPCRegister& r5) {
    larecomp::pad_diagnostics::counters.RumbleRequest(r3.u32);
    uint8_t* base = larecomp::guest::Membase();
    if (!base || r5.u32 == 0) return;
    if (!larecomp::settings::controller_vibration.Get()) {
        std::memset(base + r5.u32, 0, 4);
    }
    if (r3.u32 < kUsers) {
        g_driven[r3.u32].store(ReadGuestU32(base, r5.u32), std::memory_order_relaxed);
    }
}

// What the game last asked the drivers to run for `user`: the two motor speeds in one word, left
// in the high half (0 when the option is off, since the hook zeroes them first). The Xbox trigger
// rumble (impulse_triggers.cpp) sets the whole pad's state in one call and passes these along so
// the motors the game asked for keep running. Any thread.
uint32_t VibrationDriven(uint32_t user) {
    return user < kUsers ? g_driven[user].load(std::memory_order_relaxed) : 0;
}

// Per frame, on the game's thread (Patch_DeltaTimePre): the option was turned off while a
// motor was running.
void TickVibration() {
    if (larecomp::settings::controller_vibration.Get()) return;
    auto* input = larecomp::sdk::Input();
    if (!input) return;
    for (uint32_t user = 0; user < kUsers; ++user) {
        if (g_driven[user].exchange(0, std::memory_order_relaxed) == 0) continue;
        const rex::hid::PadVibration stop{0, 0};
        const auto result = input->SetVibration(user, stop);
        LARECOMP_APP_INFO("[Vibration] off: motors of user {} stopped (input layer answered {})",
                          user, result ? "ok" : result.error().message);
    }
}
#endif  // REXGLUE_HAS_XEO3_TARGET
