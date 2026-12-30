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
#include "online_speak_live.h"
#include "vote_kick/vote_session.h"
#include "session_address.h"
#include "room_leader.h"
#include "join_answer.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "settings/larecomp_settings.h"
#include "larecomp_guest.h"
#include "profile/larecomp_profile_store.h"
#include "server_auto_game.h"
#include "name_resolver_game.h"
#include "online_toast.h"
#include "mc_engine/core/config_save.h"
#include <rex/platform/file.h>
#include <rex/kernel/guest_memory.h>
#include <rex/kernel/object/kernel_thread.h>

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
    return true;  // jump to the return at 0x823882E4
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

// Why a join failed. The game shows one message for every refusal, so these
// lines are the only record of the host's answer. On the joining side a failed
// join with no answer line means the host never replied; on the hosting side a
// request with no answer line means the host ignored it. No player is named.
namespace {

uint8_t JoinAnswerDetail(uint32_t data, uint32_t size) {
    auto* rt = REX_RUNTIME();
    auto* mem = rt ? larecomp::guest::AddressSpace(rt) : nullptr;
    if (!mem || size == 0 || !IsGuestPtr(data)) return 0;
    return static_cast<uint8_t>(GuestRead32(mem, data) >> 24);
}

void LogJoinAnswer(const char* what, uint32_t code, uint32_t data, uint32_t size) {
    LARECOMP_APP_INFO("[online] {}: code={} ({})", what, code,
                      larecomp::online::JoinAnswerName(code, JoinAnswerDetail(data, size)));
}

// True when the hosting side may write a line now (JoinLogBudget).
bool JoinHostLineAllowed() {
    static std::mutex mutex;
    static larecomp::online::JoinLogBudget budget;
    const uint64_t now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                   std::chrono::steady_clock::now().time_since_epoch())
                                                   .count());
    uint32_t left_out = 0;
    std::lock_guard<std::mutex> lock(mutex);
    if (!budget.Take(now, left_out)) return false;
    if (left_out) LARECOMP_APP_INFO("[online] {} join request lines were not logged", left_out);
    return true;
}

}  // namespace

// Joining side: sub_824CDB10 has just read the answer. r11 = code, r5 = data
// size, the data itself is on the stack. The answer arrives in one of two ways.
void Hook_JoinAnswerReply(PPCRegister& r11, PPCRegister& r5, const PPCRegister& r1) {
    LogJoinAnswer("host answered the join request", r11.u32, r1.u32 + 632, r5.u32);
}
void Hook_JoinAnswerClose(PPCRegister& r11, PPCRegister& r5, const PPCRegister& r1) {
    LogJoinAnswer("host answered the join request", r11.u32, r1.u32 + 1688, r5.u32);
}

// Hosting side. A request that was read (sub_824889B8), a refusal
// (sub_82486CD8: r5 = code, r6 = data, r7 = size) and an acceptance.
void Hook_JoinRequestSeen() {
    if (JoinHostLineAllowed()) LARECOMP_APP_INFO("[online] join request received");
}
void Hook_JoinRefusalSent(PPCRegister& r5, PPCRegister& r6, PPCRegister& r7) {
    if (JoinHostLineAllowed()) LogJoinAnswer("join request answered", r5.u32, r6.u32, r7.u32);
}
void Hook_JoinAcceptSent() {
    if (JoinHostLineAllowed()) LogJoinAnswer("join request answered", 3, 0, 0);
}

// A join that gives up without an answer from the host. Each line names the step;
// a step is only reached when the player joins, so these need no limit.
namespace {

// A field of one of the game's objects, 0 when the object is not readable.
uint32_t JoinField(uint32_t object, uint32_t offset) {
    auto* rt = REX_RUNTIME();
    auto* mem = rt ? larecomp::guest::AddressSpace(rt) : nullptr;
    if (!mem || !IsGuestPtr(object) || !IsGuestPtr(object + offset)) return 0;
    return GuestRead32(mem, object + offset);
}

}  // namespace

// The setup task: r31 = the task, +28 its step. +1204 counts the times the host
// was asked for its settings (ten, a second and a quarter apart, is no reply).
void Hook_JoinSetupFailed(PPCRegister& r31) {
    const uint32_t step = JoinField(r31.u32, 28);
    LARECOMP_APP_INFO("[online] join gave up while getting ready: step {} ({}), host asked {} times", step,
                      larecomp::online::JoinSetupStepName(step), step == 3 ? JoinField(r31.u32, 1204) : 0);
}
void Hook_JoinSetupBusy(PPCRegister& r3) {
    LARECOMP_APP_INFO("[online] join gave up while getting ready: step 2, the game counted {} in a room already",
                      r3.u32);
}
// r3 = whether the room's settings were accepted. When not, say which of the
// game's conditions did not hold: the session's state (1), a command still
// pending, and two values the settings must share with the session.
void Hook_JoinSettingsCheck(PPCRegister& r3, PPCRegister& r31) {
    if (r3.u32 & 0xFF) return;
    const uint32_t session = JoinField(r31.u32, 12) + 2264;
    const uint32_t settings = r31.u32 + 456;
    // All small numbers (-1 is unset): none names a player or a room. The network
    // type is 1 online and 2 system link, the game type 0 ranked and 1 standard.
    const auto value = [](uint32_t object, uint32_t offset) {
        return static_cast<int32_t>(JoinField(object, offset));
    };
    LARECOMP_APP_INFO("[online] join gave up while getting ready: step 4, the room's settings were refused (state {}, "
                      "pending {}, network type: room {}, ours {}; game type: room {}, ours {}; room flags {})",
                      value(session, 8), JoinField(session, 1972) != 0, value(settings, 0), value(session, 208),
                      value(settings, 528), value(session, 736), value(settings, 532));
}
// The join task: r31 = the task, +28 its step.
void Hook_JoinFailed(PPCRegister& r31) {
    const uint32_t step = JoinField(r31.u32, 28);
    LARECOMP_APP_INFO("[online] join failed: step {} ({})", step, larecomp::online::JoinStepName(step));
}
// Right after the game is given the host's acceptance: a zero low byte is its no.
void Hook_JoinAcceptCheck(PPCRegister& r3, PPCRegister& r31) {
    if (r3.u32 & 0xFF) return;
    Hook_JoinFailed(r31);
}
// Where the join task ends. Only step 1 (getting ready failed) is news here:
// the other ways in have their own line or did not fail.
void Hook_JoinEnded(PPCRegister& r31) {
    if (JoinField(r31.u32, 28) == 1) Hook_JoinFailed(r31);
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
    larecomp::online::room_generation.Ready(v != 0);
    larecomp::vote_kick::session.Room(v != 0, larecomp::online::room_generation.Current());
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

constexpr uint32_t kNetMgrGlobal       = 0x8286D800;
constexpr uint32_t kPresenceOffset     = 1184;  // presence manager in the net manager
constexpr uint32_t kPresenceRecords    = 16;    // four 104-byte player records
constexpr uint32_t kPresenceRecordSize = 104;
constexpr uint32_t kRecordSignedIn     = 92;    // u8, 0x80 = signed in (sub_824E70E0)
constexpr uint32_t kRecordFlags        = 100;   // u8, 0x10 = rebuild (sub_824E88A0)
constexpr uint32_t kMacCachedFlag      = 0x828D75A2;

rex::kernel::GuestAddressSpace* Mem() {
    auto* rt = REX_RUNTIME();
    return rt ? larecomp::guest::AddressSpace(rt) : nullptr;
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

bool SystemLinkSessionUp() { return g_session_up.load(std::memory_order_relaxed); }

bool SystemLinkOnGuestThread() {
    return rex::kernel::KernelThread::IsInThread() &&
           rex::kernel::KernelThread::GetCallingThread()->IsGuestThread();
}

#include "system_link_switch.inc"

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

void SystemLinkSessionCreated(uint32_t flags) {
    larecomp::online::room_generation.Creating(flags, SystemLinkSessionUp());
    g_room_leader.Created(flags);
}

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

#else // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/heap.h>

bool Patch_BypassContentCheck(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5) { return false; }
void Hook_DumpJoinBlob(PPCRegister& r4) {}
void Hook_JoinAnswerReply(PPCRegister&, PPCRegister&, const PPCRegister&) {}
void Hook_JoinAnswerClose(PPCRegister&, PPCRegister&, const PPCRegister&) {}
void Hook_JoinRequestSeen() {}
void Hook_JoinRefusalSent(PPCRegister&, PPCRegister&, PPCRegister&) {}
void Hook_JoinAcceptSent() {}
void Hook_JoinSetupFailed(PPCRegister&) {}
void Hook_JoinSetupBusy(PPCRegister&) {}
void Hook_JoinSettingsCheck(PPCRegister&, PPCRegister&) {}
void Hook_JoinFailed(PPCRegister&) {}
void Hook_JoinAcceptCheck(PPCRegister&, PPCRegister&) {}
void Hook_JoinEnded(PPCRegister&) {}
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
