#ifndef REXGLUE_HAS_XEO3_TARGET
//
// Xbox LIVE privileges of the signed-in profile.
//
//   sub_82457608  the game's wrapper over XamUserCheckPrivilege (r3 = user
//                 index, r4 = privilege, r5 = BOOL* result). It answers the
//                 questions the menus ask about multiplayer, communications and
//                 player-created content.
//
// The SDK denies every privilege, which the game reads as a profile that may
// not use LIVE features: Rate My Ride, for one, opens "Your gamer profile does
// not support all player-created content" and offers to change profile. A
// console profile with full access is granted the three below. The
// *_FRIENDS_ONLY variants (251, 246) keep the SDK's answer: they describe a
// restricted profile.
//
// The voice code (sub_82750B60) calls XamUserCheckPrivilege directly and does
// not come through here.
//
// The number plate follows the same kind of rule. Before a car is sent to the
// other players, sub_822761D0 reads one "plate verified" byte of it and writes
// MDNTCLB over the plate when the byte is 0. The byte is set only by the LIVE
// text check (sub_82392A20, XStringVerify), and the SDK completes that task
// without a result, which the game reads as a refused plate. The car change menu
// (sub_826B2800) has its own copy of the same test.
#include <cstdint>

#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include "larecomp_guest.h"
#include "mc_engine/online/online_common.h"

REX_EXTERN(__imp__rex_sub_82457608);  // check privilege

namespace {

constexpr uint32_t kPrivilegeUserCreatedContent = 247;
constexpr uint32_t kPrivilegeCommunications = 252;
constexpr uint32_t kPrivilegeMultiplayerSessions = 254;

}  // namespace

extern "C" REX_FUNC(rex_sub_82457608) {
    const uint32_t privilege = ctx.r4.u32;
    const uint32_t result_ptr = ctx.r5.u32;

    __imp__rex_sub_82457608(ctx, base);

    // A failed call (bad user index, profile not signed in to LIVE) stays as it is.
    if (ctx.r3.u32 != 0 || result_ptr == 0) {
        return;
    }
    if (privilege == kPrivilegeUserCreatedContent || privilege == kPrivilegeCommunications ||
        privilege == kPrivilegeMultiplayerSessions) {
        if (auto* memory = larecomp::guest::AddressSpace()) {
            GuestWrite32(memory, result_ptr, 1);
        }
    }
}

// Before the cmplwi of the "plate verified" byte of the car being sent:
// 0x82276224 in sub_822761D0 (r8) and 0x826B2CE0 in sub_826B2800 (r6).
void Hook_NetPlateVerified(PPCRegister& verified) {
    verified.u64 = 1;
}

#else
// XEO3 stub so the linker resolves a codegen call.
#include <rex/ppc/context.h>
void Hook_NetPlateVerified(PPCRegister&) {}
#endif  // REXGLUE_HAS_XEO3_TARGET
