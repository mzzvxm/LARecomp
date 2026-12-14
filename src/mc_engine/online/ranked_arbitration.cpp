#ifndef REXGLUE_HAS_XEO3_TARGET
//
// Ranked match arbitration.
//
// Before a ranked race starts, the host registers the session with LIVE and gets
// back the list of machines that registered (XSessionArbitrationRegister).
// rlMatch's register task (sub_8252C0E8, host only) marks bit 0x20 on every
// match member found in that list and then drops every member without it. The
// SDK completes the call without filling the list, so the host dropped all the
// others and the joiner lost the session at the start of the race.
//
// There is no arbitration service here, so an empty list is read as "everyone in
// the match registered". A filled list is left to the game.
#include <cstdint>

#include <rex/ppc/context.h>
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/online/online_common.h"

namespace {

constexpr uint32_t kTaskMatch = 12;           // register task: the rlMatch
constexpr uint32_t kTaskResults = 52;         // register task: XSESSION_REGISTRATION_RESULTS
constexpr uint32_t kMatchMembers = 2076;      // rlMatch: member pointers
constexpr uint32_t kMatchMemberCount = 2204;  // rlMatch: how many of them
constexpr uint32_t kMemberFlags = 60;         // member: flag byte
constexpr uint8_t kMemberRegistered = 0x20;
constexpr uint32_t kMaxMembers = (kMatchMemberCount - kMatchMembers) / 4;

}  // namespace

// 0x8252C2A0, in sub_8252C0E8 between the loop that marks the registered members
// and the one that drops the rest. r28 = the register task.
void Hook_RankedArbitrationRegister(PPCRegister& r28) {
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory || !IsGuestPtr(r28.u32)) return;

    const uint32_t results = GuestRead32(memory, r28.u32 + kTaskResults);
    if (IsGuestPtr(results) && GuestRead32(memory, results) != 0) return;

    const uint32_t match = GuestRead32(memory, r28.u32 + kTaskMatch);
    if (!IsGuestPtr(match)) return;
    const uint32_t count = GuestRead32(memory, match + kMatchMemberCount);
    if (count > kMaxMembers) return;

    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t member = GuestRead32(memory, match + kMatchMembers + i * 4);
        if (!IsGuestPtr(member)) continue;
        const uint8_t flags = *memory->TranslateVirtual<const uint8_t*>(member + kMemberFlags);
        GuestWrite8(memory, member + kMemberFlags, flags | kMemberRegistered);
    }
    LARECOMP_APP_INFO("[online] ranked arbitration: no registrant list, {} match member(s) taken as registered", count);
}

#else
// XEO3 stub so the linker resolves a codegen call.
#include <rex/ppc/context.h>
void Hook_RankedArbitrationRegister(PPCRegister&) {}
#endif  // REXGLUE_HAS_XEO3_TARGET
