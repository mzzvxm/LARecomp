#include "server_alias.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
//
// System Link (LAN) online session hooks.
//
// The peer-to-peer System Link session works (host/join/cruise) via the RAGE
// session layer relayed by the online client. These hooks smooth over the
// session join content (DLC) compatibility check, which is symmetric and wrongly
// demands DLC even when nobody owns any.
//
// Registered as midasm hooks in larecomp_config.toml:
//   sub_823882B8 region  Patch_BypassContentCheck
//   sub_8238B7E0         Hook_DumpJoinBlob (diagnostic)
//

#include "online_common.h"
#include "system_link.h"
#include "session_address.h"
#include "room_leader.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "settings/larecomp_settings.h"
#include "larecomp_guest.h"
#include "profile/larecomp_profile_store.h"
#include "server_auto_game.h"
#include "mc_engine/core/config_save.h"
#include <rex/platform/file.h>
#include <rex/kernel/guest_memory.h>

// Online session content (DLC) compatibility gate. sub_8238B7E0 runs a symmetric
// "mine is a superset of theirs" mask test twice on join; any mask difference
// fails both directions, so it wrongly demands DLC (South Central) even when
// nobody owns any. Reporting compatible unconditionally kills both directions.
// Only reachable from sub_8238B7E0, so singleplayer is untouched.
//
// Args at entry: r3 = ptr to local mask dword, r4 = remote mask value (test A)
// or local mask value (test B), r5 = mode (0 = 32-bit compare, 1 = low byte).
// When online_diag is on we dump both masks plus the global content mask
// (0x827E9170) and the valid-vehicle-profile count (obj 0x8288E920 +0x53C).
bool Patch_BypassContentCheck(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5) {
    if (larecomp::settings::online_diag.Get()) {
        auto* rt = REX_RUNTIME();
        auto* mem = rt ? larecomp::guest::AddressSpace(rt) : nullptr;
        if (mem) {
            uint32_t local_ptr = static_cast<uint32_t>(r3.u64);
            uint32_t local_mask = IsGuestPtr(local_ptr) ? GuestRead32(mem, local_ptr) : 0;
            uint32_t other = static_cast<uint32_t>(r4.u64);
            uint32_t mode = static_cast<uint32_t>(r5.u64);
            uint32_t global_mask = GuestRead32(mem, 0x827E9170);
            uint32_t valid_count = GuestRead32(mem, 0x8288E920 + 0x53C);
            LARECOMP_APP_INFO(
                "[online-diag] ContentCheck mode={} localMask=0x{:08X} other=0x{:08X} "
                "globalMask=0x{:08X} validVehicles={}",
                mode, local_mask, other, global_mask, valid_count);
        }
    }
    if (!larecomp::settings::online_ignore_content_check.Get()) return false;
    r3.u64 = 1;
    return true;  // jump to the blr at 0x823882E4
}

// Diagnostic: dump the session-settings blob the join content check reads.
// sub_8238B7E0(a1=r3=obj, a2=r4=blob) reads MaxPlayers (id 0x10000008) and the
// content mask (ids 0x1000002D+) from this blob. On the joiner the blob is built
// from the found session's search-result properties; if it is empty/garbage the
// join fails (wrong MaxPlayers). This dumps the count word (blob[0]) and the
// parsed key fields. Read-only; gated by online_diag.
void Hook_DumpJoinBlob(PPCRegister& r4) {
    if (!larecomp::settings::online_diag.Get()) return;
    auto* rt = REX_RUNTIME();
    auto* mem = rt ? larecomp::guest::AddressSpace(rt) : nullptr;
    if (!mem) return;

    uint32_t blob = static_cast<uint32_t>(r4.u64);
    if (!IsGuestPtr(blob)) {
        LARECOMP_APP_INFO("[online-diag] JoinBlob ptr=0x{:08X} (not a guest ptr)", blob);
        return;
    }

    // Header is 12 bytes: count@0 then two dwords. Entries start at blob+12,
    // each {id@0, value@4}; stride is 8, or 12 for 64-bit ids (high nibble 2/3/7).
    uint32_t count = GuestRead32(mem, blob + 0);

    uint32_t vehicle_class = 0xFFFFFFFF;  // id 0x10000008
    uint32_t max_players = 0xFFFFFFFF;    // id 0x1000000F
    uint32_t content_mask = 0;            // rebuilt from Content0..7 (0x1000002D+)

    uint32_t off = blob + 12;
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        uint32_t id = GuestRead32(mem, off);
        uint32_t val = GuestRead32(mem, off + 4);
        uint32_t nibble = id >> 28;
        if (id == 0x10000008) vehicle_class = val;
        else if (id == 0x1000000F) max_players = val;
        else if (id >= 0x1000002D && id <= 0x10000034) {
            if (val == 1) content_mask |= (1u << (id - 0x1000002D));
        }
        off += (nibble == 2 || nibble == 3 || nibble == 7) ? 12u : 8u;
    }

    LARECOMP_APP_INFO(
        "[online-diag] JoinBlob ptr=0x{:08X} count={} VehicleClass={} MaxPlayers={} "
        "ContentMask=0x{:02X}",
        blob, count, static_cast<int32_t>(vehicle_class), static_cast<int32_t>(max_players),
        content_mask);
}

// [invite-probe] The online session net-event handler (guest sub_8226D8F8,
// registered on the RAGE session by mcNetManager) raises the in-cruise race
// invite prompt "ol_invite_request_msg" on event id 13. Logging the event ids
// (deduped) shows whether an invite actually reaches the invitee: if id 13 never
// appears when the other player sends a challenge, the invite is lost upstream
// (the XInviteSend / XLIVEBASE 0x0002 no-op, see [invite-probe] in the SDK).
// r4 = event source, r5 = event id. Read-only. Remove once the flow is mapped.
void Hook_InviteReceiveProbe(PPCRegister& r4, PPCRegister& r5) {
    uint32_t src = static_cast<uint32_t>(r4.u64);
    uint32_t ev = static_cast<uint32_t>(r5.u64);
    static uint32_t last = 0xFFFFFFFFu;
    if (ev != last) {
        last = ev;
        LARECOMP_APP_INFO("[invite-probe] net event id={} src=0x{:08X} (13 = race invite)", ev, src);
    }
}

// [invite-probe] SEND side. sub_8228B4A0 is the race-invite send handler: it calls
// sub_82486A58(session+144, target, 1, "ol_invite_request_msg", 0). Logging its
// entry confirms whether challenging a player actually triggers an invite send.
// r3 = handler obj, r4 = target player object.
void Hook_InviteSendProbe(PPCRegister& r3, PPCRegister& r4) {
    LARECOMP_APP_INFO("[invite-probe] SEND handler sub_8228B4A0 fired: obj=0x{:08X} target=0x{:08X}",
                      static_cast<uint32_t>(r3.u64), static_cast<uint32_t>(r4.u64));
}

// [invite-probe] The session message-send primitive (sub_82486A58). a1=r3 msg mgr,
// a2=r4 target xuid list, a3=r5 target count. Internally it drops targets whose
// xuid matches a local player (sub_824F92F8) -- if System Link peers share a
// default xuid the invite target gets filtered out and nothing is sent. Log the
// count and the first target xuid so we can see if a recipient survives.
void Hook_InviteSendPrimitiveProbe(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5) {
    auto* rt = REX_RUNTIME();
    auto* mem = rt ? larecomp::guest::AddressSpace(rt) : nullptr;
    uint32_t targets = static_cast<uint32_t>(r4.u64);
    uint32_t count = static_cast<uint32_t>(r5.u64);
    uint32_t xhi = 0, xlo = 0;
    if (mem && IsGuestPtr(targets)) {
        xhi = GuestRead32(mem, targets + 0);
        xlo = GuestRead32(mem, targets + 4);
    }
    LARECOMP_APP_INFO("[invite-probe] msg-send count={} target0_xuid=0x{:08X}{:08X}", count, xhi,
                      xlo);
}

// ---------------------------------------------------------------------------
// [challenge-probe] "Propose a Challenge" gates.
//
// Verified flow (IDA, MCLA default.xex):
//   sub_82280E38  builds the signal as a DEADLINE on the *local* network clock:
//                 now = sub_8226B2F0(netmgr) -> deadline = now + timeout (5..35s)
//   sub_8227B770  publishes it directly if we own broadcast-data group 0
//                 (sub_8227E750), otherwise messages the owner, who republishes.
//   sub_822837B8  the owner writes the group-0 broadcast properties
//                 (0=type 1=race 2=1 3=DEADLINE 5=index 7=challenger gamer id).
//   sub_82282EB8  every peer gets net event 24 and decides whether to raise the
//                 phone prompt "ol_accept_challenge" (via sub_82282C38).
//
// The prompt is gated on the RAGE network clock in four places. The player-list
// status is not - it rides the per-player netPlayer props (sub_82274120) - which
// is exactly why the other players see "in a race" but never get the invite.
//
// Gate order inside sub_82282EB8, every one a silent beq:
//   0x82282EFC  sub_8226B2A0  clock started (+92 & 0x80) AND synced (& 0x40)
//   0x82282F1C  sub_822952B0  property 3 replicated to this peer
//   0x82282F74  sub_82293EB0  deadline > my network time
//   0x82282FB0  sub_8227E670  challenger resolved from property 7
// plus the same deadline test on the owner before it republishes (0x82283850).
//
// The previous probes sat at 0x82282F14 / 0x82282F68, i.e. *after* the clock
// gate's branch: if the clock gate is the one failing they can never fire, which
// is why the earlier two-machine runs logged nothing conclusive. The set below
// covers the clock gate itself and prints the two times actually being compared.
// ---------------------------------------------------------------------------

namespace {

// Challenge timestamps are rage netTime: {int32 seconds, float fraction}.
struct ChallengeTime {
    uint32_t sec = 0;
    float frac = 0.0f;
    double value() const { return static_cast<double>(static_cast<int32_t>(sec)) + frac; }
};

bool ReadChallengeTime(rex::kernel::GuestAddressSpace* mem, uint32_t ea, ChallengeTime& out) {
    if (!mem || !IsGuestPtr(ea)) return false;
    out.sec = GuestRead32(mem, ea + 0);
    uint32_t raw = GuestRead32(mem, ea + 4);
    std::memcpy(&out.frac, &raw, sizeof(out.frac));
    return true;
}

// mcNetManager (dword_8286F1D8) +8 = the network clock (mcNetworkClock, a
// rage netTimeSync subclass). There is no GuestRead8 helper, so the flag byte at
// +92 is taken from the top of the big-endian dword there.
struct ClockState {
    bool valid = false;
    uint32_t flags = 0;      // +92: 0x80 = started, 0x40 = has a synced time
    uint32_t offset_ms = 0;  // +16: netTimeSync offset applied to the raw timer
    uint32_t high_ms = 0;    // +84: monotonic high-water mark of the reported time
};

ClockState ReadClock(rex::kernel::GuestAddressSpace* mem) {
    ClockState st;
    if (!mem) return st;
    uint32_t netmgr = GuestRead32(mem, 0x8286F1D8);
    if (!IsGuestPtr(netmgr)) return st;
    uint32_t clock = GuestRead32(mem, netmgr + 8);
    if (!IsGuestPtr(clock)) return st;
    st.flags = GuestRead32(mem, clock + 92) >> 24;
    st.offset_ms = GuestRead32(mem, clock + 16);
    st.high_ms = GuestRead32(mem, clock + 84);
    st.valid = true;
    return st;
}

}  // namespace

// Gate 1, receiver (0x82282EF4): r3 = sub_8226B2A0() = clock started AND synced.
// 0 here means this peer's network clock is unusable and NO challenge prompt can
// ever appear, no matter who sends it. The flag dump separates the two causes:
//   started=0            -> sub_8226D120 never resolved the group-0 owner, so the
//                           clock was never started in client mode (rec+11780 /
//                           sub_82482560 path).
//   started=1 synced=0   -> the netTimeSync request/response on connection
//                           channel 10 is not completing against the host.
void Hook_ChallengeClockGate(PPCRegister& r3) {
    static int last_ok = -1;
    static uint32_t last_flags = 0xFFFFFFFFu;
    int ok = static_cast<int>(r3.u64 & 0xFF);
    auto* rt = REX_RUNTIME();
    ClockState st = ReadClock(rt ? larecomp::guest::AddressSpace(rt) : nullptr);
    if (ok == last_ok && st.flags == last_flags) return;
    last_ok = ok;
    last_flags = st.flags;
    LARECOMP_APP_INFO(
        "[challenge-probe] receiver clock gate = {} (started={} synced={} offset={}ms now={}ms)",
        ok, (st.flags & 0x80) ? 1 : 0, (st.flags & 0x40) ? 1 : 0,
        static_cast<int32_t>(st.offset_ms), st.high_ms);
}

// Gate 2, receiver (0x82282F14): r3 = sub_822952B0(challengeObj, 3) = did the
// group-0 broadcast property 3 (the deadline) replicate to this peer at all.
// 0 means the challenge never arrived here; non-zero means the time gate below
// decides.
void Hook_ChallengeProp3Gate(PPCRegister& r3) {
    static int last = -1;
    int v = static_cast<int>(r3.u64 & 0xFF);
    if (v == last) return;
    last = v;
    LARECOMP_APP_INFO("[challenge-probe] receiver property-3 (deadline) present = {}", v);
}

// Gate 3, receiver (0x82282F68): sub_82293EB0(deadline, now) - the prompt only
// shows while the challenge has not expired. r3 = &deadline (produced on the
// SENDER's clock), r4 = &now (this peer's clock). A negative delta larger than
// the challenge window (5..35s) means the two clocks are in different domains,
// i.e. netTimeSync never aligned them.
void Hook_ChallengeTimeGate(PPCRegister& r3, PPCRegister& r4) {
    auto* rt = REX_RUNTIME();
    auto* mem = rt ? larecomp::guest::AddressSpace(rt) : nullptr;
    ChallengeTime deadline, now;
    if (!ReadChallengeTime(mem, static_cast<uint32_t>(r3.u64), deadline)) return;
    if (!ReadChallengeTime(mem, static_cast<uint32_t>(r4.u64), now)) return;
    LARECOMP_APP_INFO(
        "[challenge-probe] receiver time gate: deadline={:.3f}s now={:.3f}s delta={:+.3f}s pass={}",
        deadline.value(), now.value(), deadline.value() - now.value(),
        deadline.value() > now.value() ? 1 : 0);
}

// Sender/owner side (0x82283818): r3 = sub_8227E750() = do I own broadcast group
// 0. sub_822837B8 only publishes the challenge when this is 1; a guest's
// "Propose a Challenge" is messaged to the owner, which republishes. If this logs
// 1 on more than one machine the group ownership is ambiguous.
void Hook_ChallengeIsGroupHost(PPCRegister& r3) {
    static int last = -1;
    int v = static_cast<int>(r3.u64 & 0xFF);
    if (v == last) return;
    last = v;
    LARECOMP_APP_INFO("[challenge-probe] publish: am I the group-0 owner = {}", v);
}

// Sender/owner side (0x82283850): the same deadline test, run by the owner before
// it writes the properties. r3 = &deadline (from the requesting peer), r4 = &now
// (owner's clock). If this fails, nothing is published and NOBODY sees the invite
// while the requester's own player state has already flipped to "challenging" -
// the exact symptom being chased.
void Hook_ChallengeHostPublishGate(PPCRegister& r3, PPCRegister& r4) {
    auto* rt = REX_RUNTIME();
    auto* mem = rt ? larecomp::guest::AddressSpace(rt) : nullptr;
    ChallengeTime deadline, now;
    if (!ReadChallengeTime(mem, static_cast<uint32_t>(r3.u64), deadline)) return;
    if (!ReadChallengeTime(mem, static_cast<uint32_t>(r4.u64), now)) return;
    LARECOMP_APP_INFO(
        "[challenge-probe] publish time gate: deadline={:.3f}s now={:.3f}s delta={:+.3f}s pass={}",
        deadline.value(), now.value(), deadline.value() - now.value(),
        deadline.value() > now.value() ? 1 : 0);
}

// Gate 4, receiver (0x82282FAC): r3 = sub_8227E670(mgr, &gamerId) with the gamer
// id taken from broadcast property 7. 0 = the challenger could not be resolved to
// a live player on this machine, and sub_82282C38 (the prompt) is never called.
// The gamer id is 8 bytes derived from abEnet ^ hash32(gamertag), NOT the XUID.
void Hook_ChallengeResolveChallenger(PPCRegister& r3) {
    static uint32_t last = 0xFFFFFFFFu;
    uint32_t v = static_cast<uint32_t>(r3.u64);
    if (v == last) return;
    last = v;
    LARECOMP_APP_INFO("[challenge-probe] challenger resolved from property 7 = 0x{:08X}", v);
}

// Everything below is inside sub_82282C38, the function that actually raises the
// phone prompt. It has four more gates after the ones in sub_82282EB8, and any of
// them silently swallows the challenge (the requester's player state has already
// flipped to "challenging", which is the reported symptom).

// 0x82282C78: r11 = *(mgr+0x10) = challenge state, must not be 4. Also dumps the
// global "a challenge prompt is already pending" byte at 0x82873D94, which blocks
// a second prompt until sub_82291508 clears it.
void Hook_PromptEntryGate(PPCRegister& r11) {
    static uint32_t last_state = 0xFFFFFFFFu;
    static uint32_t last_pending = 0xFFFFFFFFu;
    auto* rt = REX_RUNTIME();
    auto* mem = rt ? larecomp::guest::AddressSpace(rt) : nullptr;
    uint32_t state = static_cast<uint32_t>(r11.u64);
    uint32_t pending = mem ? (GuestRead32(mem, 0x82873D94) >> 24) : 0xFFFFFFFFu;
    if (state == last_state && pending == last_pending) return;
    last_state = state;
    last_pending = pending;
    LARECOMP_APP_INFO("[challenge-probe] prompt entry: state={} (4 blocks) pending_flag={}", state,
                      pending);
}

// 0x82282C9C: r3 = sub_82293EB0(deadline, now) again, this time on the prompt path.
void Hook_PromptTimeGate(PPCRegister& r3) {
    static int last = -1;
    int v = static_cast<int>(r3.u64 & 0xFF);
    if (v == last) return;
    last = v;
    LARECOMP_APP_INFO("[challenge-probe] prompt time gate pass = {}", v);
}

// 0x82282DB0: r11 = *(mgr+0x10) once more, this time it must be exactly 0 or the
// prompt is replaced by sub_8268EE10(*mgr, 20, 3, -1) - no popup, no error.
void Hook_PromptStateIdle(PPCRegister& r11) {
    static uint32_t last = 0xFFFFFFFFu;
    uint32_t v = static_cast<uint32_t>(r11.u64);
    if (v == last) return;
    last = v;
    LARECOMP_APP_INFO("[challenge-probe] prompt state-idle gate: state={} (needs 0)", v);
}

// 0x82282DC8: r3 = sub_822090B8() = the "Invisible" or "Tutorial" flow state
// reports done (vfunc 0x138). 0 here means the game considers the player not ready
// to be prompted.
void Hook_PromptFlowGate(PPCRegister& r3) {
    static int last = -1;
    int v = static_cast<int>(r3.u64 & 0xFF);
    if (v == last) return;
    last = v;
    LARECOMP_APP_INFO("[challenge-probe] prompt flow gate (Invisible/Tutorial) = {}", v);
}

// 0x82282DE4: r3 = sub_821E80F8(dword_82874374, idx) - a bounds + non-null lookup
// in a table, with idx = *(challenger+0x88) carried in r25. 0 means the entry for
// this challenger is missing on the receiver, and the prompt is dropped.
void Hook_PromptTableGate(PPCRegister& r3, PPCRegister& r25) {
    static int last = -1;
    static uint32_t last_idx = 0xFFFFFFFFu;
    int v = static_cast<int>(r3.u64 & 0xFF);
    uint32_t idx = static_cast<uint32_t>(r25.u64);
    if (v == last && idx == last_idx) return;
    last = v;
    last_idx = idx;
    LARECOMP_APP_INFO("[challenge-probe] prompt table gate = {} (index={})", v,
                      static_cast<int32_t>(idx));
}

// 0x82282E8C: sub_8264F2F8 - the phone prompt is going up right now.
void Hook_PromptRaised() {
    LARECOMP_APP_INFO("[challenge-probe] PROMPT RAISED (ol_accept_challenge)");
}

// ---------------------------------------------------------------------------
// [clock-probe] Why the network clock never starts.
//
// sub_8226D120 is the only thing that ever starts mcNetworkClock, and it runs
// every tick. Layout (verified in IDA):
//
//   0x8226D134  r3  = sub_8226BE68()   session up at all
//   0x8226D14C  r10 = clock->flags(+92), bit 0x80 = already started -> bail
//   0x8226D15C  r3  = sub_8227E750()   am I the session owner
//                     1 -> SERVER mode straight away
//                     0 -> the CLIENT branch below, which has four more gates
//   0x8226D1C0  r31 = *(sessionRec + 0x2E04)   the owner's peer record
//   0x8226D1FC  r3  = sub_82482560(...)        owner address resolved
//   0x8226D21C  r5  = mode about to be passed to sub_82294BB8 (1 = server,
//                     2 = client), r7 = connection channel (10)
//
// A guest that never reaches 0x8226D21C keeps started=0 forever, which is
// exactly what larecomp_025 shows, and with started=0 the challenge receiver
// (sub_82282EB8) bails at its very first gate.
// ---------------------------------------------------------------------------

// The last answer of the game's "session up at all" (sub_8226BE68), as the net tick that asks it every frame saw it. Read by the server
// browser's join (SystemLinkSessionUp): a join does not start from inside a session. Any thread.
//
// It cannot stay true after a session ends (checked in the generated code, 2026-11-22, for the online review). The hook below sits at
// the first call of sub_8226D120, which runs unconditionally (no branch before it) in sub_8226FD30, the net manager's tick; that is
// called from exactly one place, the game's main loop sub_82131508 (a straight line from the loop label: no condition skips it), and
// the join's own tick (TickServerBrowserJoin, from sub_822C1FA8, called only from the same loop right after) runs on that same thread
// in that same iteration. So every read the join makes sees the answer of the net tick of the same frame, and a session that ended
// is seen as ended at the next frame. Before the first tick the value is false (no session), and nothing else reads it (the
// status file and --join_server's end state go through the join's phase). Under REXGLUE_HAS_XEO3_TARGET the hook is not compiled
// and the value stays false, which only means the join never refuses from "in a session" there.
static std::atomic<bool> g_session_up{false};

// 0x8226D134
void Hook_ClockSessionReady(PPCRegister& r3) {
    static int last = -1;
    int v = static_cast<int>(r3.u64 & 0xFF);
    g_session_up.store(v != 0, std::memory_order_relaxed);
    if (v == last) return;
    last = v;
    LARECOMP_APP_INFO("[clock-probe] session ready (sub_8226BE68) = {}", v);
}

// 0x8226D15C. Unlike the publish-side probe this runs every tick, so it tracks
// host/guest continuously instead of only when someone proposes a challenge.
void Hook_ClockAmOwner(PPCRegister& r3) {
    static int last = -1;
    int v = static_cast<int>(r3.u64 & 0xFF);
    if (v == last) return;
    last = v;
    LARECOMP_APP_INFO("[clock-probe] am I the session owner = {} ({})", v,
                      v ? "SERVER clock" : "CLIENT clock, must resolve the host");
}

// 0x8226D1C0: r31 = *(sessionRec + 0x2E04), the owner's peer record. 0 here
// means nobody has been recorded as the owner (sub_82297B68 never matched the
// host's XNADDR), so a guest can never start its clock.
void Hook_ClockOwnerRecord(PPCRegister& r31) {
    static uint32_t last = 0xFFFFFFFFu;
    uint32_t v = static_cast<uint32_t>(r31.u64);
    if (v == last) return;
    last = v;
    LARECOMP_APP_INFO("[clock-probe] owner peer record (+0x2E04) = 0x{:08X}", v);
}

// 0x8226D1FC: r3 = sub_82482560(session, ownerPeerId, &out) - resolve the owner
// to a sendable address.
void Hook_ClockResolveOwner(PPCRegister& r3) {
    static int last = -1;
    int v = static_cast<int>(r3.u64 & 0xFF);
    if (v == last) return;
    last = v;
    LARECOMP_APP_INFO("[clock-probe] resolve owner address (sub_82482560) = {}", v);
}

// 0x8226D21C: about to call sub_82294BB8(clock, msgId, mode, addr, channel).
void Hook_ClockStarting(PPCRegister& r5, PPCRegister& r7) {
    static uint32_t last = 0xFFFFFFFFu;
    uint32_t mode = static_cast<uint32_t>(r5.u64);
    if (mode == last) return;
    last = mode;
    LARECOMP_APP_INFO("[clock-probe] STARTING clock mode={} ({}) channel={}", mode,
                      mode == 1 ? "SERVER" : "CLIENT", static_cast<uint32_t>(r7.u64));
}

// 0x8227B79C, inside sub_8227B770: r3 = sub_8227E750(). This is the fork the
// challenge takes when the player hits "Propose a Challenge":
//   1 -> publish the group-0 broadcast right here (sub_822837B8)
//   0 -> send a request to the owner instead, who republishes
// r29 carries the a4 argument, which picks which of the two guest message
// shapes is used (sub_8227B070 vs sub_8227B0E8).
void Hook_ChallengeProposeRoute(PPCRegister& r3, PPCRegister& r29) {
    int owner = static_cast<int>(r3.u64 & 0xFF);
    LARECOMP_APP_INFO("[challenge-probe] propose route: owner={} -> {} (a4=0x{:08X})", owner,
                      owner ? "publish locally" : "message the owner",
                      static_cast<uint32_t>(r29.u64));
}

// 0x82282EA8: the fallback taken whenever one of the three gates above fails -
// sub_8268EE10(*mgr, 20, 3, -1) instead of the popup.
void Hook_PromptDropped() {
    LARECOMP_APP_INFO("[challenge-probe] prompt DROPPED (fallback path, no popup)");
}

// ── Online switched on and off without a restart ────────────────────────
//
// The game takes its network identity when it opens its sockets. The bind is
// where the SDK routes a socket through the relay -- only if mcla_online_enable
// is on at that moment -- and getsockname is where the socket learns its own
// address. A signed-in player's record keeps the XNADDR it was built with. A
// process that booted offline and switched online later therefore had a port
// 1000 the relay never knew and a 127.0.0.1 in its own records, and joins timed
// out after 13 s.
//
// The game's own cable-unplugged path redoes all of it, so a switch makes it
// run:
//
//   sub_82272370, the net manager update (*0x8286D800), every frame:
//     sub_824FB560 socket manager -> sub_82500F98 net hardware state 0/1/2
//       state 2, link down  -> sub_82500EA0, state 0: every socket closed
//       state 0, link up    -> state 1, then 2: every socket reopened
//                              (sub_8252FD78: socket, bind, getsockname)
//     sub_824E8D70 -> sub_824E88A0 presence: a signed-in player's record with
//       bit 0x10 set is rebuilt from a fresh XNetGetTitleXnAddr -- what the
//       game does for XN_SYS_PROFILESETTINGCHANGED
//
// The MAC is read once and cached (sub_824E6148, flag byte 0x828D75A2), and
// the gamer handle is derived from it, so that cache goes first.
//
// With the cvar on, the presence
// records rebuilt in the same update ask the SDK for the title's address, and
// that first ask is where the SDK starts its client and waits for the server's
// first answer (up to mcla_online_connect_timeout_ms, with the game frozen) --
// switching the cvar back off if none comes, before the sockets reopen. Either
// way they reopen consistent with the cvar.
//
// Off has to close the sockets while online is still on: the SDK only takes a
// socket out of the relay's table when it is closed with online on, and a
// relayed packet for one left there is written into a freed object. So off is
// link down (closed, online on -- put back on if the F4 overlay already turned
// it off), then the cvar, then link up.
//
// Another relay is the same cycle with online left on: the server setting
// changes while every socket is closed, and the SDK connects its client again
// at the next ask for the title's address.

namespace {

constexpr const char* kOnlineCvar = "mcla_online_enable";
constexpr const char* kServerCvar = "mcla_online_server";
// Net updates after the sockets closed before the new relay is judged: they
// reopen two updates later and the SDK has given up on a silent server by then.
constexpr uint32_t kRelaySettleUpdates = 30;

constexpr uint32_t kNetMgrGlobal       = 0x8286D800;
constexpr uint32_t kPresenceOffset     = 1184;  // presence manager in the net manager
constexpr uint32_t kPresenceRecords    = 16;    // four 104-byte player records
constexpr uint32_t kPresenceRecordSize = 104;
constexpr uint32_t kRecordSignedIn     = 92;    // u8, 0x80 = signed in (sub_824E70E0)
constexpr uint32_t kRecordFlags        = 100;   // u8, 0x10 = rebuild (sub_824E88A0)
constexpr uint32_t kMacCachedFlag      = 0x828D75A2;

enum LinkRequest : int {
    kLinkNone,
    kLinkOnline,       // reset the network with online on
    kLinkOffline,      // close the sockets while still online
    kLinkOfflineFlip,  // sockets closed: switch the cvar off before they reopen
    kLinkRelay,        // close the sockets to change the relay
    kLinkRelayFlip,    // sockets closed: change the server before they reopen
};

std::atomic<int> g_link_request{kLinkNone};
// Net updates seen (Hook_NetLinkWhileUp) and the count when the last request
// came in. A switch on is taken two updates later: the wait for the server
// freezes the game in that update, and the menu's CONNECTING frame has to be
// on screen first.
std::atomic<uint32_t> g_net_updates{0};
std::atomic<uint32_t> g_request_update{0};
// What the game's sockets were last set up with: -1 = not known yet, 0 =
// offline, 1 = online.
std::atomic<int> g_link_applied{-1};
// Set while this file writes the cvar itself, so the change callback in
// pause_menu.cpp does not take that for the player's own switch.
thread_local bool t_setting_cvar = false;
// A change of relay: the addresses, whether the game was online before it, and
// the net update the new one went in at (0 = none to judge). Apart from
// g_link_request, which the SDK's own switch-off overwrites.
std::mutex g_relay_mutex;
std::string g_relay_next;
std::string g_relay_previous;
bool g_relay_was_online = false;
bool g_relay_for_now = false;  // not written down, whether the server answers or not
bool g_relay_was_auto = false;
std::atomic<uint32_t> g_relay_settle{0};

rex::kernel::GuestAddressSpace* Mem() {
    auto* rt = REX_RUNTIME();
    return rt ? larecomp::guest::AddressSpace(rt) : nullptr;
}

bool OnlineLive() { return larecomp::cvar::GetFlagByName(kOnlineCvar) == "true"; }

void SetOnlineCvar(bool on) {
    t_setting_cvar = true;
    larecomp::cvar::SetFlagByName(kOnlineCvar, on ? "true" : "false");
    t_setting_cvar = false;
}

// Unknown until the first switch says otherwise: by the time anything asks,
// the boot (and the SDK's own switch-off, if the server was down) is done, so
// the cvar is what the sockets were opened with.
int Applied() {
    int a = g_link_applied.load();
    if (a < 0) {
        a = OnlineLive() ? 1 : 0;
        g_link_applied.store(a);
    }
    return a;
}

// The network update calls the socket and presence managers on the same thread.
thread_local bool refresh_gamers = false;

// Drops the MAC cache and flags every signed-in player record for a rebuild,
// which the presence manager does later in the same net update.
void RefreshLocalPlayers(rex::kernel::GuestAddressSpace* mem) {
    refresh_gamers = true;
    GuestWrite8(mem, kMacCachedFlag, 0);
    const uint32_t netmgr = GuestRead32(mem, kNetMgrGlobal);
    if (!IsGuestPtr(netmgr)) return;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t rec =
            netmgr + kPresenceOffset + kPresenceRecords + i * kPresenceRecordSize;
        if (!(*mem->TranslateVirtual<const uint8_t*>(rec + kRecordSignedIn) & 0x80)) continue;
        const uint8_t flags = *mem->TranslateVirtual<const uint8_t*>(rec + kRecordFlags);
        GuestWrite8(mem, rec + kRecordFlags, uint8_t(flags | 0x10));
    }
}

void SetServer(const std::string& address, bool for_now) {
    if (for_now)
        larecomp::SetCvarForScene(kServerCvar, larecomp::server_alias::DialAddress(address));
    else
        larecomp::cvar::SetFlagByName(kServerCvar, address);
}

// The new relay has had its time: keep it, or go back to the one before.
void JudgeRelay() {
    std::string next, previous;
    bool was_online = false, for_now = false, was_auto = false;
    {
        std::lock_guard<std::mutex> lock(g_relay_mutex);
        next = g_relay_next;
        previous = g_relay_previous;
        was_online = g_relay_was_online;
        for_now = g_relay_for_now;
        was_auto = g_relay_was_auto;
    }
    if (OnlineLive() && for_now) {
        LARECOMP_APP_INFO("[online] on {} for this search", larecomp::server_alias::ShownAddress(next));
        return;
    }
    if (OnlineLive()) {
        std::vector<larecomp::profiles::ConfigEdit> edits;
        edits.push_back({kServerCvar, larecomp::profiles::QuoteTomlString(larecomp::server_alias::ShownAddress(next))});
        edits.push_back({kOnlineCvar, "true"});
        larecomp::cvar::SetFlagByName("mcla_online_auto", "false");
        edits.push_back({"mcla_online_auto", "false"});
        if (!larecomp::profiles::EditConfig(rex::platform::GetExecutableFolder() / "larecomp.toml", edits))
            LARECOMP_APP_WARN("[online] could not write the new server to larecomp.toml");
        LARECOMP_APP_INFO("[online] now on {}", larecomp::server_alias::ShownAddress(next));
        return;
    }
    LARECOMP_APP_WARN("[online] {} did not answer; back to {}", next, previous);
    SetServer(previous, for_now);
    if (!for_now) larecomp::server_auto::ChoiceFailed(was_auto);
    if (!was_online) return;
    // Not flagged as this file's own write: pause_menu.cpp holds it again.
    larecomp::cvar::SetFlagByName(kOnlineCvar, "true");
    g_link_applied.store(0);
    SystemLinkOnlineRequest(true);
}

}  // namespace

// sub_82272370, just after sub_824E8D70 rebuilt presence. sub_824E7FF0
// does not send a sign-in change for an address-only refresh, so the copy
// at local gamer +16 (sub_822715D0) still has the previous address. Both
// host and join take their player from there (sub_82273760 and sub_82273628).
void Hook_NetPresenceUpdated(PPCRegister& r30) {
    if (!refresh_gamers) return;
    refresh_gamers = false;
    auto* mem = Mem();
    if (!mem) return;
    const uint32_t gamers = GuestRead32(mem, r30.u32 + 4284);  // sub_82270170
    if (!IsGuestPtr(gamers)) return;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t rec = r30.u32 + kPresenceOffset + kPresenceRecords + i * kPresenceRecordSize;
        const uint32_t local = gamers + i * 10832 + 16;
        const uint32_t previous = GuestRead32(mem, local);
        if (larecomp::online::RefreshGamerAddress(mem->TranslateVirtual<uint8_t*>(local),
                                                 mem->TranslateVirtual<const uint8_t*>(rec), i))
            LARECOMP_APP_INFO("[online] local gamer {} address {:08X} -> {:08X}", i, previous, GuestRead32(mem, local));
    }
}

bool SystemLinkRelayRequest(const std::string& address, bool for_now) {
    if (address.empty() || SystemLinkSessionUp() || SystemLinkOnlinePending() != 0) return false;
    const bool was_online = SystemLinkOnlineConnected();
    // Before the server in use is read: a server held for now is let go of first.
    const bool was_auto = !for_now && larecomp::server_auto::ChooseServer();
    {
        std::lock_guard<std::mutex> lock(g_relay_mutex);
        g_relay_next = address;
        g_relay_previous = larecomp::cvar::GetFlagByName(kServerCvar);
        g_relay_was_online = was_online;
        g_relay_for_now = for_now;
        g_relay_was_auto = was_auto;
    }
    // Before the request is queued: the change callback queues a plain switch on.
    if (!was_online) larecomp::cvar::SetFlagByName(kOnlineCvar, "true");
    g_request_update.store(g_net_updates.load());
    g_link_request.store(kLinkRelay);
    LARECOMP_APP_INFO("[online] server {} requested: the network resets on the next update", address);
    return true;
}

void SystemLinkOnlineRequest(bool on) {
    // A request is always a flip of what is set up now; the first one is
    // also how that becomes known if the overlay changed the cvar first.
    int unknown = -1;
    g_link_applied.compare_exchange_strong(unknown, on ? 0 : 1);
    g_request_update.store(g_net_updates.load());
    g_link_request.store(on ? kLinkOnline : kLinkOffline);
    LARECOMP_APP_INFO("[online] switch {} requested: the network resets on the next update",
                      on ? "on" : "off");
}

void SystemLinkOnlineLatchOffline() {
    int unknown = -1;
    g_link_applied.compare_exchange_strong(unknown, 0);
}

int SystemLinkOnlinePending() {
    if (g_relay_settle.load() != 0) return 1;
    switch (g_link_request.load()) {
    case kLinkRelay:
    case kLinkRelayFlip:
    case kLinkOnline:      return 1;
    case kLinkOffline:
    case kLinkOfflineFlip: return -1;
    default:               return 0;
    }
}

bool SystemLinkOnlineConnected() { return OnlineLive() && Applied() == 1; }

bool SystemLinkOnlineSettingCvar() { return t_setting_cvar; }

bool SystemLinkSessionUp() { return g_session_up.load(std::memory_order_relaxed); }

namespace {

constexpr uint32_t kXNetQosListen = 0x827BD2B4;

// Takes the listing down again, as the game's own release does.
void WithdrawRoom() {
    constexpr uint32_t kListenRelease = 0x10;
    auto* rt = REX_RUNTIME();
    PPCFunc* listen = rt ? rt->FindFunction(kXNetQosListen).value_or(nullptr) : nullptr;
    if (!listen) return;
    larecomp::guest::Call<uint32_t>(listen, 1u, 0u, 0u, 0u, 0u, kListenRelease);
    LARECOMP_APP_INFO("[online] the room this player took over is gone: no longer listed");
}

// There is no call to hand a room over, so the new leader makes the two a host makes: XSessionCreate
// with the host flag, which lets this player announce, and XNetQosListen, which lists it. The
// session information XSessionCreate writes goes into scratch memory; the game keeps its own.
void AnnounceRoom() {
    constexpr uint32_t kXMsgStartIORequest = 0x827BD0B4;
    constexpr uint32_t kInfoAt = 32, kNonceAt = 96, kBytes = 112;
    constexpr uint32_t kHostFlag = 0x01, kListenEnableWithData = 0x09;
    auto* mem = Mem();
    auto* rt = REX_RUNTIME();
    if (!mem || !rt) return;
    PPCFunc* create = rt->FindFunction(kXMsgStartIORequest).value_or(nullptr);
    PPCFunc* listen = rt->FindFunction(kXNetQosListen).value_or(nullptr);
    static uint32_t args = 0;
    if (!args) args = mem->SystemHeapAlloc(kBytes);
    if (!create || !listen || !args) {
        LARECOMP_APP_WARN("[online] this player leads the room now, but it cannot be listed");
        return;
    }
    std::memset(mem->TranslateVirtual<uint8_t*>(args), 0, kBytes);
    // {session object, flags, public slots, private slots, xuid, session info, nonce}
    GuestWrite32(mem, args + 4, kHostFlag);
    GuestWrite32(mem, args + 8, 4);
    GuestWrite32(mem, args + 20, args + kInfoAt);
    GuestWrite32(mem, args + 24, args + kNonceAt);
    larecomp::guest::Call<uint32_t>(create, 0xFBu, 0x000B0010u, 0u, args, 28u);
    // (caller, id, data, data size, unused, flags)
    larecomp::guest::Call<uint32_t>(listen, 1u, 0u, 0u, 0u, 0u, kListenEnableWithData);
    LARECOMP_APP_INFO("[online] this player leads the room now: listed");
}

larecomp::online::RoomLeader g_room_leader;

}  // namespace

void SystemLinkSessionCreated(uint32_t flags) { g_room_leader.Created(flags); }

void SystemLinkQosListened(uint32_t flags) { g_room_leader.Listened(flags); }

void SystemLinkRoomLeaderTick() {
    constexpr uint32_t kIsSessionOwner = 0x8227E750;
    const bool online = SystemLinkOnlineConnected();
    const bool up = SystemLinkSessionUp();
    bool owner = false;
    if (up) {
        auto* rt = REX_RUNTIME();
        PPCFunc* fn = rt ? rt->FindFunction(kIsSessionOwner).value_or(nullptr) : nullptr;
        if (!fn) return;
        owner = (larecomp::guest::Call<uint32_t>(fn) & 0xFF) != 0;
    }
    switch (g_room_leader.Tick(online, up, owner)) {
    case larecomp::online::RoomLeader::Action::kAnnounce: AnnounceRoom(); break;
    case larecomp::online::RoomLeader::Action::kWithdraw: WithdrawRoom(); break;
    case larecomp::online::RoomLeader::Action::kNone: break;
    }
}

// 0x82500FC8 in sub_82500F98, reached while the net hardware is up (state !=
// 0), right after `bl sub_8244A680`: r3 is XNetGetEthernetLinkStatus. A zero
// here is the game's own cable-unplugged path -- sub_82500EA0 drops the state
// to 0 and sub_824FB560 closes every socket in this same update.
void Hook_NetLinkWhileUp(PPCRegister& r3) {
    const uint32_t update = g_net_updates.fetch_add(1) + 1;
    const uint32_t settle = g_relay_settle.load();
    if (settle != 0 && update - settle >= kRelaySettleUpdates) {
        g_relay_settle.store(0);
        JudgeRelay();
    }
    int req = g_link_request.load();
    if (req == kLinkRelay) {
        // As for a switch on: the menu's frame first, the wait for the server after.
        if (update - g_request_update.load() < 2) return;
        if (!g_link_request.compare_exchange_strong(req, kLinkRelayFlip)) return;
        if (!OnlineLive()) SetOnlineCvar(true);
        r3.u64 = 0;
        LARECOMP_APP_INFO("[online] network reset (server): sockets close now");
        return;
    }
    if (req != kLinkOnline && req != kLinkOffline) return;
    const bool on = req == kLinkOnline;
    if (on && update - g_request_update.load() < 2) return;
    auto* mem = Mem();
    if (!mem) return;

    const bool live = OnlineLive();
    // Already the way it was asked for: nothing to reset.
    const bool done = on ? (live && Applied() == 1) : (!live && Applied() == 0);
    // Taken with a compare: a newer request from the overlay's thread stays
    // queued for the next update instead of being dropped.
    if (!g_link_request.compare_exchange_strong(
            req, done ? kLinkNone : (on ? kLinkNone : kLinkOfflineFlip)))
        return;
    if (done) return;

    // Going online: the automatic choice is made now, and a move made for one search ends.
    if (on) larecomp::server_auto::BeforeOnline();
    if (!live) SetOnlineCvar(true);
    if (on) {
        RefreshLocalPlayers(mem);
        g_link_applied.store(1);
    }
    r3.u64 = 0;
    LARECOMP_APP_INFO("[online] network reset ({}): sockets close now and reopen two updates later",
                      on ? "on" : "off");
}

// 0x82500FEC in sub_82500F98, reached while the net hardware is down (state
// 0), right after the second `bl sub_8244A680`. Every socket is closed at this
// point and this update brings the link back, so this is where online goes
// off: the reopen two updates later binds with it off, and the player records
// are rebuilt from the offline address.
void Hook_NetLinkWhileDown(PPCRegister& r3) {
    (void)r3;
    int relay = kLinkRelayFlip;
    if (g_link_request.compare_exchange_strong(relay, kLinkNone)) {
        auto* mem = Mem();
        if (!mem) return;
        std::string next;
        bool for_now = false;
        {
            std::lock_guard<std::mutex> lock(g_relay_mutex);
            next = g_relay_next;
            for_now = g_relay_for_now;
        }
        g_relay_settle.store(g_net_updates.load() + 1);
        SetServer(next, for_now);
        g_link_applied.store(1);
        RefreshLocalPlayers(mem);
        return;
    }
    int expected = kLinkOfflineFlip;
    if (!g_link_request.compare_exchange_strong(expected, kLinkNone)) return;
    auto* mem = Mem();
    if (!mem) return;

    SetOnlineCvar(false);
    RefreshLocalPlayers(mem);
    g_link_applied.store(0);
    LARECOMP_APP_INFO("[online] switched off; sockets reopen offline");
}

#else // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/heap.h>

bool Patch_BypassContentCheck(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5) { return false; }
void Hook_DumpJoinBlob(PPCRegister& r4) {}
void Hook_InviteReceiveProbe(PPCRegister& r4, PPCRegister& r5) {}
void Hook_InviteSendProbe(PPCRegister& r3, PPCRegister& r4) {}
void Hook_InviteSendPrimitiveProbe(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5) {}
void Hook_ChallengeClockGate(PPCRegister& r3) {}
void Hook_ChallengeProp3Gate(PPCRegister& r3) {}
void Hook_ChallengeTimeGate(PPCRegister& r3, PPCRegister& r4) {}
void Hook_ChallengeIsGroupHost(PPCRegister& r3) {}
void Hook_ChallengeHostPublishGate(PPCRegister& r3, PPCRegister& r4) {}
void Hook_ChallengeResolveChallenger(PPCRegister& r3) {}
void Hook_PromptEntryGate(PPCRegister& r11) {}
void Hook_PromptTimeGate(PPCRegister& r3) {}
void Hook_PromptStateIdle(PPCRegister& r11) {}
void Hook_PromptFlowGate(PPCRegister& r3) {}
void Hook_PromptTableGate(PPCRegister& r3, PPCRegister& r25) {}
void Hook_PromptRaised() {}
void Hook_PromptDropped() {}
void Hook_ClockSessionReady(PPCRegister& r3) {}
void Hook_ClockAmOwner(PPCRegister& r3) {}
void Hook_ClockOwnerRecord(PPCRegister& r31) {}
void Hook_ClockResolveOwner(PPCRegister& r3) {}
void Hook_ClockStarting(PPCRegister& r5, PPCRegister& r7) {}
void Hook_ChallengeProposeRoute(PPCRegister& r3, PPCRegister& r29) {}
void Hook_NetLinkWhileUp(PPCRegister& r3) {}
void Hook_NetLinkWhileDown(PPCRegister& r3) {}
void Hook_NetPresenceUpdated(PPCRegister&) {}
void SystemLinkRoomLeaderTick() {}
void SystemLinkSessionCreated(uint32_t) {}
void SystemLinkQosListened(uint32_t) {}
#endif // REXGLUE_HAS_XEO3_TARGET
