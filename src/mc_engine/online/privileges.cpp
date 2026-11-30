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

#endif  // REXGLUE_HAS_XEO3_TARGET
