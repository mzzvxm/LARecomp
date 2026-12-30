#ifndef REXGLUE_HAS_XEO3_TARGET
//
// XSession glue (game-side), shared by Xbox LIVE and System Link.
//
// The Xbox LIVE emulation layer itself (XLIVEBASE / XGI presence, invites,
// storage, matchmaking) lives in the rexglue SDK; this module holds the
// game-side midasm hooks that keep the game and that layer from hurting each
// other.
//
// XSessionCreate's guest wrapper (sub_8274B440, every online session the game
// makes: System Link and LIVE, host and joiner) does
//
//   XamSessionCreateHandle(&h); XamSessionRefObjByHandle(h, &obj);
//   buffer = { obj, flags, public, private, xuid, &session_info, &nonce };
//   XMsgStartIORequest(0xFB, 0xB0010, overlapped, buffer, 0x1C);
//
// XAM's session object is a placeholder here: XamSessionRefObjByHandle hands
// back 0xDEADF00D, and the 0xB0010 handler then stores 0xDEADF00D *at* that
// address. 0xDEADF00D is not an invalid address on this memory map: the
// 0xC0000000 physical view puts it on physical 0x1EADF00D, which the game's own
// heaps also reach through the 0xA0000000 view as 0xBEADF00D. Every session the
// game created wrote four bytes into whatever game object lived there. With
// the mods in models/, that was a race prop's owner (mcProp at 0xBEADF000, its
// inst pointer at +16): the next online race start re-synced the prop and
// dereferenced the broken pointer (race_props.cpp has the measurement and a
// guard that stays as a safety net).
//
// The handler only stores to that pointer when it is non-zero, and nothing on
// either side reads the object, so the buffer goes out with 0 instead.
//
// Registered as a midasm hook in larecomp_config.toml:
//   0x8274B584  word write to buffer+0 (r11 = obj, r31 = flags)   Hook_SessionCreateObject
//

#include "online_common.h"
#include "larecomp_guest.h"
#include "session_address.h"
#include "system_link.h"
#include <rex/kernel/guest_memory.h>

#include <atomic>

void Hook_SessionCreateObject(PPCRegister& r11, PPCRegister& r31) {
    SystemLinkSessionCreated(static_cast<uint32_t>(r31.u64));
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) {
        LARECOMP_APP_INFO(
            "[xsession] XSessionCreate: placeholder session object {:08X} left out of the "
            "request, so XAM no longer writes into guest memory there",
            static_cast<uint32_t>(r11.u64));
    }
    r11.u64 = 0;
}

// Entry of the game's XNetQosListen wrapper (sub_8244A5E0, the only way it
// makes that call): r7 = flags.
void Hook_QosListen(PPCRegister& r7) {
    SystemLinkQosListened(static_cast<uint32_t>(r7.u64));
}

// sub_824E2E30 has just created a System Link session. The copy at 0x824E2F60
// replaces its hostAddress (r31+112) with the player address (r31+8).
// Preserve the relay address if the player is stale. sub_824E5BE0 sends
// this record in search answers.
void Hook_SessionHostAddress(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5) {
    auto* rt = REX_RUNTIME();
    auto* mem = rt ? larecomp::guest::AddressSpace(rt) : nullptr;
    if (!mem || r5.u32 != 36) return;
    const uint32_t session = GuestRead32(mem, r3.u32);
    const uint32_t player = GuestRead32(mem, r4.u32);
    if (larecomp::online::KeepSessionAddress(mem->TranslateVirtual<const uint8_t*>(r3.u32),
                                             mem->TranslateVirtual<const uint8_t*>(r4.u32))) {
        LARECOMP_APP_INFO("[xsession] keeping host address {:08X} over cached player address {:08X}", session, player);
        r5.u64 = 0;
    }
}

#else // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>

void Hook_SessionCreateObject(PPCRegister& r11, PPCRegister& r31) {}
void Hook_QosListen(PPCRegister&) {}
void Hook_SessionHostAddress(PPCRegister&, PPCRegister&, PPCRegister&) {}

#endif // REXGLUE_HAS_XEO3_TARGET
