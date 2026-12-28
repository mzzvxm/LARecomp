#ifndef REXGLUE_HAS_XEO3_TARGET
//
// The state of the car being driven, against programs that write into the game's memory while the game's physics are in force
// (stock_physics.cpp says when that is, and looks after the physics values and the nitro). What was changed is put back,
// without a word to anybody.
//
// Damage, mcCarDamage at +20 of the car: +36 what the car has, +40 what the next hit is added to, floats, 0 for a new car.
// They go down in these alone:
//   sub_82342810  reset, r3 = damage
//   sub_82342B70  takes a hit, r3 = damage; a room sends the driver's here too
//   sub_82343178, sub_82343378  work a hit out, r3 = damage
//   sub_822A8AC8, sub_822AC168  put a car back on the road
#include "car_state_watch.h"

#include <atomic>
#include <bit>
#include <mutex>
#include <string>
#include <unordered_set>

#include <rex/ppc/context.h>

#include "car_state_rules.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "online_common.h"
#include "settings/immortal.h"

REX_EXTERN(__imp__rex_sub_82342810);
REX_EXTERN(__imp__rex_sub_82342B70);
REX_EXTERN(__imp__rex_sub_82343178);
REX_EXTERN(__imp__rex_sub_82343378);
REX_EXTERN(__imp__rex_sub_822A8AC8);
REX_EXTERN(__imp__rex_sub_822AC168);

namespace larecomp::car_state {
namespace {

using GuestMemory = rex::kernel::GuestAddressSpace;

constexpr uint32_t kCarDamage = 20;
constexpr uint32_t kDamageShown = 36;
constexpr uint32_t kDamageNext = 40;

// Off only in a build made to find out what the game itself writes: differences are logged and left alone.
#ifdef LARECOMP_PHYSICS_WATCH_LOG_ONLY
constexpr bool kPutBack = false;
#else
constexpr bool kPutBack = true;
#endif

struct Watch {
    std::mutex mutex;
    // Guest addresses, 0 for not looked after. Read without the mutex, to pass by the other cars'.
    std::atomic<uint32_t> damage_at{0};
    DamageWatch damage;
    std::unordered_set<std::string> seen;
};
Watch& g_watch = larecomp::Leak<Watch>();

// Each kind once per run: a value held by another program would fill the log. Under the mutex.
void LogOnce(const char* what, float found, float kept) {
    if (g_watch.seen.insert(what).second)
        LARECOMP_APP_INFO("[physics-watch] {} was changed in memory, {:g} for {:g}{}", what, found, kept,
                          kPutBack ? "; put back" : "");
}

float ReadFloat(GuestMemory* memory, uint32_t at) { return std::bit_cast<float>(GuestRead32(memory, at)); }

Damage ReadDamage(GuestMemory* memory, uint32_t object) {
    return {ReadFloat(memory, object + kDamageShown), ReadFloat(memory, object + kDamageNext)};
}

// All under the mutex.
void SettleDamage(GuestMemory* memory, uint32_t object) {
    const Damage now = ReadDamage(memory, object);
    const Damage kept = g_watch.damage.Settle(now);
    if (now == kept) return;
    if (now.shown != kept.shown)
        LogOnce("damage", now.shown, kept.shown);
    else
        LogOnce("damage before the next hit", now.next, kept.next);
    if (!kPutBack) return g_watch.damage.Given(now);
    GuestWrite32(memory, object + kDamageShown, std::bit_cast<uint32_t>(kept.shown));
    GuestWrite32(memory, object + kDamageNext, std::bit_cast<uint32_t>(kept.next));
}

// Around a place of the game that lowers the damage. `object` is whose, or 0 where that is not at hand.
template <class Original>
void AroundDamage(uint32_t object, Original&& original) {
    const uint32_t watched = g_watch.damage_at.load(std::memory_order_relaxed);
    auto* memory = watched && (!object || object == watched) ? larecomp::guest::AddressSpace() : nullptr;
    if (!memory) return original();
    {
        std::lock_guard<std::mutex> lock(g_watch.mutex);
        SettleDamage(memory, watched);
    }
    original();
    std::lock_guard<std::mutex> lock(g_watch.mutex);
    if (g_watch.damage_at.load() == watched) g_watch.damage.Given(ReadDamage(memory, watched));
}

}  // namespace

void Check(GuestMemory* memory, uint32_t car) {
    uint32_t damage = GuestRead32(memory, car + kCarDamage);
    if (!IsGuestPtr(damage)) damage = 0;

    std::lock_guard<std::mutex> lock(g_watch.mutex);
    if (g_watch.damage_at.exchange(damage) != damage) {
        if (damage) g_watch.damage.Given(ReadDamage(memory, damage));
    } else if (damage) {
        SettleDamage(memory, damage);
    }
}

void Forget() {
    std::lock_guard<std::mutex> lock(g_watch.mutex);
    g_watch.damage_at.store(0);
}

}  // namespace larecomp::car_state

using namespace larecomp::car_state;

extern "C" REX_FUNC(rex_sub_82342810) {
    AroundDamage(ctx.r3.u32, [&] { __imp__rex_sub_82342810(ctx, base); });
}
extern "C" REX_FUNC(rex_sub_82342B70) {
    AroundDamage(ctx.r3.u32, [&] { __imp__rex_sub_82342B70(ctx, base); });
}
extern "C" REX_FUNC(rex_sub_82343178) {
    AroundDamage(ctx.r3.u32, [&] { __imp__rex_sub_82343178(ctx, base); });
}
extern "C" REX_FUNC(rex_sub_82343378) {
    AroundDamage(ctx.r3.u32, [&] { __imp__rex_sub_82343378(ctx, base); });
}
extern "C" REX_FUNC(rex_sub_822A8AC8) {
    AroundDamage(0, [&] { __imp__rex_sub_822A8AC8(ctx, base); });
}
extern "C" REX_FUNC(rex_sub_822AC168) {
    AroundDamage(0, [&] { __imp__rex_sub_822AC168(ctx, base); });
}

#else  // REXGLUE_HAS_XEO3_TARGET
#include "car_state_watch.h"
namespace larecomp::car_state {
void Check(rex::kernel::GuestAddressSpace*, uint32_t) {}
void Forget() {}
}  // namespace larecomp::car_state
#endif
