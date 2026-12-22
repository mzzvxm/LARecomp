// How often a player's car is sent to the others.
//
// The game reads mcNetSyncPolicies from tune/net/mcnet.xml. For each remote player sub_82298738
// (vehicle state) and sub_82298658 (vehicle input) send again after
//
//     clamp(distance / VehicleSyncDistAttenuator * period, IntervalMin, IntervalMax)
//
// With the shipped values (period 250 ms, min 0.25 s, max 1 s, attenuator 100) that is 4 sends a
// second up to 100 m, falling to 1 a second from 400 m on. Lowering IntervalMin alone raises the
// rate near the car (50 ms: 20 a second within 20 m, 10 at 40 m, still 4 at 100 m) and leaves the
// far rate as it was. Only the sender needs the setting.
//
// sub_82298CB0 walks the send list on the game thread; sub_82298A70 sends one state packet.
//
// The same policies hold the longest gap (IntervalMax, +12, float seconds, 1 s), the distance the near rate holds up to
// (VehicleSyncDistAttenuator, +20, float metres, 100) and the switch BlendFromLastVisState (+32, byte). All are written
// back to the shipped value when their setting is off again.
//
// BlendFromLastVisState (IDB): sub_82332560 (the remote car's slide, per frame) ends with `if (policies+32) copy the pose
// it just drew (car+144, 4 vectors) into the slide's start pose (car+336)`, so the slide restarts every frame from the
// pose on screen. It does NOT stop the jump at the moment a state arrives: sub_822A6750 calls sub_823316C0 first, which
// copies the old PHYSICS pose into both the start pose (car+336) and the drawn pose (car+144), whatever the switch says.
// What keeps that jump small is a slide that ends before the next state: blend_ms at most the time between sends.
//
// Priority send (net_sync_priority): the game's due test sub_82298738(list r3, record r4, now f1) says "not yet" until the
// timer runs out. With the setting on the override asks net_sync_priority.h whether the car has left the straight line the
// other game follows from the last state it was sent (position, velocity), at most every 50 ms per peer, and answers
// "due" if so. Nothing changes on the wire: the game sends its usual state packet earlier.
// The 16-bit flags at record+16 (netcar+0x28) are driver control bits (0x10 an ability with a payload byte at +0x7F,
// 0x800/0x1000/0x2000/0x4000/0x8000 toggles and input modes), not collision or respawn bits; a hit or a respawn shows as
// a velocity or position error instead.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>

#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/online/net_sync_priority.h"
#include "mc_engine/online/online_common.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__rex_sub_82298CB0);  // send this car to every peer that is due
REX_EXTERN(__imp__rex_sub_82298A70);  // send one vehicle state
REX_EXTERN(__imp__rex_sub_82298738);  // is the state of this record due?

namespace {

constexpr uint32_t kNetManagerPtr = 0x8286F1D8;
constexpr uint32_t kSyncPoliciesAt = 16;       // mcNetManager -> mcNetSyncPolicies
constexpr uint32_t kIntervalMinAt = 8;         // float, seconds
constexpr uint32_t kIntervalMaxAt = 12;        // float, seconds
constexpr uint32_t kAttenuatorAt = 20;         // float, metres
constexpr uint32_t kBlendDurationAt = 24;      // int, ms
constexpr uint32_t kBlendFromVisAt = 32;       // byte
constexpr uint32_t kStateSendReturn = 0x82298DB0;
constexpr uint32_t kRecordSize = 20;
constexpr uint32_t kRecordIdAt = 0;            // u32, the remote player's net car
constexpr uint32_t kRecordDistanceAt = 12;     // float, metres
constexpr uint32_t kRecordFlagsAt = 16;        // u16, control bits since the last send
constexpr uint32_t kMaxRecords = 31;

// Where sub_82298A70 reads the car it sends (its own arguments to sub_8229B348).
constexpr uint32_t kListOwnerAt = 12;          // list -> the local player's net object
constexpr uint32_t kCarAt = 48;                // owner -> car
constexpr uint32_t kCarPhysicsAt = 8;          // car -> object holding the body at +128
constexpr uint32_t kBodyAt = 128;
constexpr uint32_t kCarMatrixAt = 272;         // matrix of the car when *(*r13 + 72) != 0
constexpr uint32_t kCarMatrixPtrAt = 28;       // else *(car+28) + 16
constexpr uint32_t kMatrixTranslationAt = 48;  // 3 floats
constexpr uint32_t kBodyVelocityAt = 272;      // 3 floats (linear velocity, INFERENCE from the packer's argument)

// Game thread only.
struct State {
    uint32_t policies = 0;
    uint32_t stock_min_bits = 0;
    uint32_t stock_blend = 0;
    uint32_t stock_max_bits = 0;
    uint32_t stock_atten_bits = 0;
    uint32_t stock_from_vis = 0;
    bool min_changed = false;
    bool blend_changed = false;
    bool max_changed = false;
    bool atten_changed = false;
    bool from_vis_changed = false;

    std::chrono::steady_clock::time_point window{};
    uint32_t sends = 0;
    uint32_t peers = 0;
    float nearest = 0.0f;
    uint32_t priority_sends = 0;
    uint32_t priority_window = 0;
};
State g_state;

// What each peer was last sent, by record index; the record id guards against a record that moved (the game swaps the
// last record into a removed one).
struct PeerSent {
    uint32_t id = 0;
    larecomp::net_sync::Sent sent;
};
PeerSent g_peers[kMaxRecords];

uint8_t GuestRead8(rex::kernel::GuestAddressSpace* memory, uint32_t addr) {
    return static_cast<uint8_t>(GuestRead32(memory, addr & ~3u) >> (24 - 8 * (addr & 3u)));
}
float GuestReadF(rex::kernel::GuestAddressSpace* memory, uint32_t addr) {
    return std::bit_cast<float>(GuestRead32(memory, addr));
}

void Apply(rex::kernel::GuestAddressSpace* memory) {
    const uint32_t manager = GuestRead32(memory, kNetManagerPtr);
    if (!IsGuestPtr(manager)) return;
    const uint32_t policies = GuestRead32(memory, manager + kSyncPoliciesAt);
    if (!IsGuestPtr(policies)) return;

    State& s = g_state;
    if (policies != s.policies) {
        s = State{};
        s.policies = policies;
        s.stock_min_bits = GuestRead32(memory, policies + kIntervalMinAt);
        s.stock_blend = GuestRead32(memory, policies + kBlendDurationAt);
        s.stock_max_bits = GuestRead32(memory, policies + kIntervalMaxAt);
        s.stock_atten_bits = GuestRead32(memory, policies + kAttenuatorAt);
        s.stock_from_vis = GuestRead8(memory, policies + kBlendFromVisAt);
        for (PeerSent& p : g_peers) p = PeerSent{};
        LARECOMP_APP_INFO("[net-sync] shipped IntervalMin {:.3f} s, IntervalMax {:.3f} s, attenuator {:.0f} m, blend {} ms, "
                          "blend from visible {}",
                          std::bit_cast<float>(s.stock_min_bits), std::bit_cast<float>(s.stock_max_bits),
                          std::bit_cast<float>(s.stock_atten_bits), s.stock_blend, s.stock_from_vis);
    }

    const int near_ms = larecomp::settings::net_sync_near_ms.Get();
    if (near_ms > 0) {
        const float seconds = static_cast<float>(std::clamp(near_ms, 16, 1000)) / 1000.0f;
        GuestWrite32(memory, policies + kIntervalMinAt, std::bit_cast<uint32_t>(seconds));
        s.min_changed = true;
    } else if (s.min_changed) {
        GuestWrite32(memory, policies + kIntervalMinAt, s.stock_min_bits);
        s.min_changed = false;
    }

    // The longest gap never drops under the shortest one (the game's clamp would then use the longest).
    const int max_ms = larecomp::settings::net_sync_max_ms.Get();
    if (max_ms > 0) {
        float seconds = static_cast<float>(std::clamp(max_ms, 100, 5000)) / 1000.0f;
        const float min_now = std::bit_cast<float>(GuestRead32(memory, policies + kIntervalMinAt));
        seconds = std::max(seconds, min_now);
        GuestWrite32(memory, policies + kIntervalMaxAt, std::bit_cast<uint32_t>(seconds));
        s.max_changed = true;
    } else if (s.max_changed) {
        GuestWrite32(memory, policies + kIntervalMaxAt, s.stock_max_bits);
        s.max_changed = false;
    }

    const int atten_m = larecomp::settings::net_sync_atten_m.Get();
    if (atten_m > 0) {
        const float metres = static_cast<float>(std::clamp(atten_m, 20, 2000));
        GuestWrite32(memory, policies + kAttenuatorAt, std::bit_cast<uint32_t>(metres));
        s.atten_changed = true;
    } else if (s.atten_changed) {
        GuestWrite32(memory, policies + kAttenuatorAt, s.stock_atten_bits);
        s.atten_changed = false;
    }

    if (larecomp::settings::net_sync_blend_from_vis.Get()) {
        GuestWrite8(memory, policies + kBlendFromVisAt, 1);
        s.from_vis_changed = true;
    } else if (s.from_vis_changed) {
        GuestWrite8(memory, policies + kBlendFromVisAt, static_cast<uint8_t>(s.stock_from_vis));
        s.from_vis_changed = false;
    }

    const int blend_ms = larecomp::settings::net_sync_blend_ms.Get();
    if (blend_ms > 0) {
        GuestWrite32(memory, policies + kBlendDurationAt,
                     static_cast<uint32_t>(std::clamp(blend_ms, 16, 1000)));
        s.blend_changed = true;
    } else if (s.blend_changed) {
        GuestWrite32(memory, policies + kBlendDurationAt, s.stock_blend);
        s.blend_changed = false;
    }
}

// One line every five seconds while this car is being sent to somebody.
void Report(rex::kernel::GuestAddressSpace* memory, uint32_t list) {
    State& s = g_state;
    const uint32_t records = GuestRead32(memory, list + 4);
    const uint32_t count = GuestRead32(memory, list + 8) >> 16;
    if (!IsGuestPtr(records) || count == 0 || count > kMaxRecords) return;

    float nearest = 1.0e9f;
    for (uint32_t i = 0; i < count; ++i) {
        const float d = std::bit_cast<float>(
            GuestRead32(memory, records + i * kRecordSize + kRecordDistanceAt));
        nearest = std::min(nearest, d);
    }
    s.peers = count;
    s.nearest = nearest;

    const auto now = std::chrono::steady_clock::now();
    if (larecomp::settings::net_sync_trace.Get()) {
        // The clock is the machine's, so the traces of two games on one PC line up.
        LARECOMP_APP_INFO("[net-trace] {} {:.3f}",
                          std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count(),
                          std::bit_cast<float>(GuestRead32(memory, records + kRecordDistanceAt)));
    }
    const float elapsed = std::chrono::duration<float>(now - s.window).count();
    if (elapsed < 5.0f) return;
    // A longer gap means nothing was being sent; start counting again without a line.
    if (elapsed < 6.0f) {
        LARECOMP_APP_INFO("[net-sync] {:.1f} states/s per peer, {} peer(s), nearest {:.0f} m, {:.1f} priority/s per peer",
                          static_cast<float>(s.sends) / elapsed / static_cast<float>(s.peers),
                          s.peers, s.nearest,
                          static_cast<float>(s.priority_window) / elapsed / static_cast<float>(s.peers));
    }
    s.window = now;
    s.sends = 0;
    s.priority_window = 0;
}

// The car the game sends to its peers, read the way sub_82298A70 hands it to the packer. False when a pointer is bad.
bool ReadLocalCar(rex::kernel::GuestAddressSpace* memory, uint32_t r13, uint32_t list,
                  larecomp::net_sync::Vec3& pos, larecomp::net_sync::Vec3& vel) {
    const uint32_t owner = GuestRead32(memory, list + kListOwnerAt);
    if (!IsGuestPtr(owner)) return false;
    const uint32_t car = GuestRead32(memory, owner + kCarAt);
    if (!IsGuestPtr(car)) return false;
    const uint32_t tls = GuestRead32(memory, r13);
    if (!IsGuestPtr(tls)) return false;
    const uint32_t matrix = GuestRead8(memory, tls + 72) != 0
                                ? car + kCarMatrixAt
                                : GuestRead32(memory, car + kCarMatrixPtrAt) + 16;
    const uint32_t object = GuestRead32(memory, car + kCarPhysicsAt);
    if (!IsGuestPtr(matrix) || !IsGuestPtr(object)) return false;
    const uint32_t body = GuestRead32(memory, object + kBodyAt);
    if (!IsGuestPtr(body)) return false;
    pos = {GuestReadF(memory, matrix + kMatrixTranslationAt), GuestReadF(memory, matrix + kMatrixTranslationAt + 4),
           GuestReadF(memory, matrix + kMatrixTranslationAt + 8)};
    vel = {GuestReadF(memory, body + kBodyVelocityAt), GuestReadF(memory, body + kBodyVelocityAt + 4),
           GuestReadF(memory, body + kBodyVelocityAt + 8)};
    return true;
}

// The slot of `record` in g_peers, or -1.
int PeerIndex(rex::kernel::GuestAddressSpace* memory, uint32_t list, uint32_t record) {
    const uint32_t records = GuestRead32(memory, list + 4);
    if (!IsGuestPtr(records) || record < records) return -1;
    const uint32_t index = (record - records) / kRecordSize;
    return index < kMaxRecords ? static_cast<int>(index) : -1;
}

}  // namespace

extern "C" REX_FUNC(rex_sub_82298CB0) {
    const uint32_t list = ctx.r3.u32;
    auto* memory = larecomp::guest::AddressSpace();
    if (memory) Apply(memory);
    __imp__rex_sub_82298CB0(ctx, base);
    if (memory && IsGuestPtr(list)) Report(memory, list);
}

// r3 = list, r4 = record, f1 = now (game seconds). Remembers what this peer is being told, for the priority rule.
extern "C" REX_FUNC(rex_sub_82298A70) {
    if (ctx.lr == kStateSendReturn) ++g_state.sends;
    const uint32_t list = ctx.r3.u32, record = ctx.r4.u32, r13 = ctx.r13.u32;
    const double now = ctx.f1.f64;
    auto* memory = larecomp::guest::AddressSpace();
    uint16_t flags = 0;
    if (memory && larecomp::settings::net_sync_priority.Get() && IsGuestPtr(record))
        flags = GuestRead16(memory, record + kRecordFlagsAt);
    __imp__rex_sub_82298A70(ctx, base);
    if (!memory || !larecomp::settings::net_sync_priority.Get()) return;
    const int index = PeerIndex(memory, list, record);
    if (index < 0) return;
    PeerSent& peer = g_peers[index];
    peer = PeerSent{};
    peer.id = GuestRead32(memory, record + kRecordIdAt);
    larecomp::net_sync::Sent sent;
    if (ReadLocalCar(memory, r13, list, sent.pos, sent.vel)) {
        sent.valid = true;
        sent.time = static_cast<float>(now);
        sent.flags = flags;
        peer.sent = sent;
    }
}

// r3 = list, r4 = record, f1 = now. The game's answer is r3 (0 or 1); r5 holds the input-due answer and is left alone.
extern "C" REX_FUNC(rex_sub_82298738) {
    const uint32_t list = ctx.r3.u32, record = ctx.r4.u32, r13 = ctx.r13.u32;
    const double now = ctx.f1.f64;
    __imp__rex_sub_82298738(ctx, base);
    if ((ctx.r3.u32 & 0xFF) != 0 || !larecomp::settings::net_sync_priority.Get()) return;
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory || !IsGuestPtr(record) || !IsGuestPtr(list)) return;
    const int index = PeerIndex(memory, list, record);
    if (index < 0) return;
    const PeerSent& peer = g_peers[index];
    if (!peer.sent.valid || peer.id != GuestRead32(memory, record + kRecordIdAt)) return;

    larecomp::net_sync::Now current;
    current.time = static_cast<float>(now);
    current.distance = GuestReadF(memory, record + kRecordDistanceAt);
    current.flags = GuestRead16(memory, record + kRecordFlagsAt);
    if (!ReadLocalCar(memory, r13, list, current.pos, current.vel)) return;
    if (larecomp::net_sync::Decide(peer.sent, current, larecomp::net_sync::Tuning{}) ==
        larecomp::net_sync::Reason::kNone)
        return;
    ctx.r3.u32 = 1;
    ++g_state.priority_window;
}
#endif
