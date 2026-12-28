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
//
// Charges of the ability, at +72 of the car: +8 how many, int; +16 how much of the next one is there, float to 1. More come
// from these alone:
//   sub_82338B68  the ability's update, r3 = ability: one more, with +16 back at 0
//   sub_82242848  the script's, r3 = car
// sub_82338160 empties them, and sub_82336128 puts them back after it when the car is only righted. sub_82338E00, r3 = ability,
// is the use of one.
//
// Speed, the collider at +128 of the object at +8 of the car, of the kind with the vtable 0x82081554: +272 velocity, +304
// momentum, vectors. Changed in its own methods alone, r3 = collider:
//   sub_8259CAA8  constructor        sub_8259BC48  reset
//   sub_8259C108  set velocity       sub_8259C138  set momentum
//   sub_8259C178  velocity out of the momentum; the ones that change the momentum call it
//   sub_8259D100  impulses           sub_8259EC10  impulses of a collision
//
// The game's cheats, bytes: 0x8288E5B0 unlimited nitro, B1 unlimited ability, B2 any ability, B4 no police, B6 no charges.
// sub_82387B38 clears them when a room or the tournament is entered and nothing sets them from there on. 0x8288E5A7, no damage,
// is one of them too, but scripts and the garage also use it, so it is held at what the game last made it. They are read at any
// point of a frame, so besides before each update of the car they are looked at where they count:
//   sub_82343880  a collision, r3 = damage           sub_82342900  wrecked, r3 = damage
//   sub_8223D450, sub_822B35E8  another ability is picked
#include "car_state_watch.h"

#include <atomic>
#include <bit>
#include <cmath>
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
REX_EXTERN(__imp__rex_sub_82343880);
REX_EXTERN(__imp__rex_sub_82342900);
REX_EXTERN(__imp__rex_sub_8223D450);
REX_EXTERN(__imp__rex_sub_822B35E8);
REX_EXTERN(__imp__rex_sub_822A8AC8);
REX_EXTERN(__imp__rex_sub_822AC168);
REX_EXTERN(__imp__rex_sub_82338B68);
REX_EXTERN(__imp__rex_sub_82338E00);
REX_EXTERN(__imp__sub_82242848);
REX_EXTERN(__imp__rex_sub_8259CAA8);
REX_EXTERN(__imp__rex_sub_8259BC48);
REX_EXTERN(__imp__rex_sub_8259C108);
REX_EXTERN(__imp__rex_sub_8259C138);
REX_EXTERN(__imp__rex_sub_8259C178);
REX_EXTERN(__imp__rex_sub_8259D100);
REX_EXTERN(__imp__rex_sub_8259EC10);
REX_EXTERN(__imp__sub_82215478);
REX_EXTERN(__imp__sub_82215498);
REX_EXTERN(__imp__rex_sub_82254ED0);
REX_EXTERN(__imp__rex_sub_82387B38);
REX_EXTERN(__imp__rex_sub_82388340);
REX_EXTERN(__imp__rex_sub_8264B2B0);
REX_EXTERN(__imp__sub_8269C240);
REX_EXTERN(__imp__rex_sub_8269F8C0);
REX_EXTERN(__imp__rex_sub_826A6330);

namespace larecomp::car_state {
namespace {

using GuestMemory = rex::kernel::GuestAddressSpace;

constexpr uint32_t kCarVehicle = 8;
constexpr uint32_t kCarDamage = 20;
constexpr uint32_t kCarAbility = 72;
constexpr uint32_t kDamageShown = 36;
constexpr uint32_t kDamageNext = 40;
constexpr uint32_t kAbilityCharges = 8;
constexpr uint32_t kAbilityFill = 16;
constexpr uint32_t kVehicleCollider = 128;
constexpr uint32_t kVelocity = 272;
constexpr uint32_t kMomentum = 304;
constexpr uint32_t kColliderVtable = 0x82081554;
constexpr uint32_t kNoDamage = 0x8288E5A7;

struct Cheat {
    uint32_t at;
    const char* name;
};
constexpr Cheat kCheats[] = {
    {0x8288E5B0, "unlimited nitro"}, {0x8288E5B1, "unlimited ability"}, {0x8288E5B2, "any ability"},
    {0x8288E5B4, "no police"},       {0x8288E5B6, "no charges"},
};

// Off only in a build made to find out what the game itself writes: differences are logged and left alone.
#ifdef LARECOMP_PHYSICS_WATCH_LOG_ONLY
constexpr bool kPutBack = false;
#else
constexpr bool kPutBack = true;
#endif

struct Watch {
    std::mutex mutex;
    // Guest addresses, 0 for not looked after. Read without the mutex, to pass by the other cars'.
    std::atomic<uint32_t> damage_at{0}, ability_at{0}, collider_at{0};
    DamageWatch damage;
    ChargeWatch charges;
    MotionWatch motion;
    std::unordered_set<std::string> seen;
};
Watch& g_watch = larecomp::Leak<Watch>();
std::atomic<uint8_t> g_no_damage{0};  // what the game last made kNoDamage

// Each kind once per run: a value held by another program would fill the log. Under the mutex.
void LogOnce(const char* what, float found, float kept) {
    if (g_watch.seen.insert(what).second)
        LARECOMP_APP_INFO("[physics-watch] {} was changed in memory, {:g} for {:g}{}", what, found, kept,
                          kPutBack ? "; put back" : "");
}

float ReadFloat(GuestMemory* memory, uint32_t at) { return std::bit_cast<float>(GuestRead32(memory, at)); }
uint8_t ReadByte(GuestMemory* memory, uint32_t at) { return *memory->TranslateVirtual<const uint8_t*>(at); }

Damage ReadDamage(GuestMemory* memory, uint32_t object) {
    return {ReadFloat(memory, object + kDamageShown), ReadFloat(memory, object + kDamageNext)};
}

Motion ReadMotion(GuestMemory* memory, uint32_t object) {
    Motion motion;
    for (uint32_t i = 0; i < 3; ++i) {
        motion[i] = GuestRead32(memory, object + kVelocity + 4 * i);
        motion[3 + i] = GuestRead32(memory, object + kMomentum + 4 * i);
    }
    return motion;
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

void SettleCharges(GuestMemory* memory, uint32_t object) {
    const int32_t now = static_cast<int32_t>(GuestRead32(memory, object + kAbilityCharges));
    const int32_t kept = g_watch.charges.Settle(now);
    if (now == kept) return;
    LogOnce("ability charges", static_cast<float>(now), static_cast<float>(kept));
    if (!kPutBack) return g_watch.charges.Given(now);
    GuestWrite32(memory, object + kAbilityCharges, static_cast<uint32_t>(kept));
}

void SettleMotion(GuestMemory* memory, uint32_t object) {
    const Motion now = ReadMotion(memory, object);
    if (g_watch.motion.Same(now)) return;
    const Motion kept = g_watch.motion.kept();
    const auto length = [](const Motion& motion) {
        const float x = std::bit_cast<float>(motion[0]), y = std::bit_cast<float>(motion[1]),
                    z = std::bit_cast<float>(motion[2]);
        return std::sqrt(x * x + y * y + z * z);
    };
    LogOnce("speed", length(now), length(kept));
    if (!kPutBack) return g_watch.motion.Given(now);
    for (uint32_t i = 0; i < 3; ++i) {
        GuestWrite32(memory, object + kVelocity + 4 * i, kept[i]);
        GuestWrite32(memory, object + kMomentum + 4 * i, kept[3 + i]);
    }
}

void SettleCheats(GuestMemory* memory) {
    const auto hold = [&](uint32_t at, uint8_t kept, const char* name) {
        const uint8_t now = ReadByte(memory, at);
        if (now == kept) return;
        LogOnce(name, now, kept);
        if (kPutBack) GuestWrite8(memory, at, kept);
    };
    for (const Cheat& cheat : kCheats) hold(cheat.at, 0, cheat.name);
    hold(kNoDamage, g_no_damage.load(), "no damage");
}

// Before a place of the game that goes by a cheat. `object` is whose damage it is about, or 0.
void BeforeCheatIsRead(uint32_t object) {
    const uint32_t watched = g_watch.damage_at.load(std::memory_order_relaxed);
    auto* memory = watched && (!object || object == watched) ? larecomp::guest::AddressSpace() : nullptr;
    if (!memory) return;
    std::lock_guard<std::mutex> lock(g_watch.mutex);
    SettleCheats(memory);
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

// Around a method of the collider. They call each other, and what is there halfway is nobody else's doing.
thread_local bool t_in_motion = false;
template <class Original>
void AroundMotion(uint32_t object, Original&& original) {
    if (object != g_watch.collider_at.load(std::memory_order_relaxed) || !object || t_in_motion) return original();
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory) return original();
    {
        std::lock_guard<std::mutex> lock(g_watch.mutex);
        SettleMotion(memory, object);
    }
    t_in_motion = true;
    original();
    t_in_motion = false;
    std::lock_guard<std::mutex> lock(g_watch.mutex);
    if (g_watch.collider_at.load() == object) g_watch.motion.Given(ReadMotion(memory, object));
}

// After a place of the game that sets kNoDamage.
void TakeNoDamage() {
    if (auto* memory = larecomp::guest::AddressSpace()) g_no_damage.store(ReadByte(memory, kNoDamage));
}

}  // namespace

void Check(GuestMemory* memory, uint32_t car) {
    const uint32_t vehicle = GuestRead32(memory, car + kCarVehicle);
    uint32_t damage = GuestRead32(memory, car + kCarDamage), ability = GuestRead32(memory, car + kCarAbility);
    uint32_t collider = IsGuestPtr(vehicle) ? GuestRead32(memory, vehicle + kVehicleCollider) : 0;
    if (!IsGuestPtr(damage)) damage = 0;
    if (!IsGuestPtr(ability)) ability = 0;
    if (!IsGuestPtr(collider) || GuestRead32(memory, collider) != kColliderVtable) collider = 0;

    std::lock_guard<std::mutex> lock(g_watch.mutex);
    SettleCheats(memory);
    if (g_watch.damage_at.exchange(damage) != damage) {
        if (damage) g_watch.damage.Given(ReadDamage(memory, damage));
    } else if (damage) {
        SettleDamage(memory, damage);
    }
    if (g_watch.ability_at.exchange(ability) != ability) {
        if (ability) g_watch.charges.Given(static_cast<int32_t>(GuestRead32(memory, ability + kAbilityCharges)));
    } else if (ability) {
        SettleCharges(memory, ability);
    }
    if (g_watch.collider_at.exchange(collider) != collider) {
        if (collider) g_watch.motion.Given(ReadMotion(memory, collider));
    } else if (collider) {
        SettleMotion(memory, collider);
    }
}

void Forget() {
    std::lock_guard<std::mutex> lock(g_watch.mutex);
    g_watch.damage_at.store(0);
    g_watch.ability_at.store(0);
    g_watch.collider_at.store(0);
}

}  // namespace larecomp::car_state

using namespace larecomp::car_state;

extern "C" REX_FUNC(rex_sub_82343880) {
    BeforeCheatIsRead(ctx.r3.u32);
    __imp__rex_sub_82343880(ctx, base);
}
extern "C" REX_FUNC(rex_sub_82342900) {
    BeforeCheatIsRead(ctx.r3.u32);
    __imp__rex_sub_82342900(ctx, base);
}
extern "C" REX_FUNC(rex_sub_8223D450) {
    BeforeCheatIsRead(0);
    __imp__rex_sub_8223D450(ctx, base);
}
extern "C" REX_FUNC(rex_sub_822B35E8) {
    BeforeCheatIsRead(0);
    __imp__rex_sub_822B35E8(ctx, base);
}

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

extern "C" REX_FUNC(rex_sub_82338B68) {
    const uint32_t object = ctx.r3.u32;
    auto* memory = object && object == g_watch.ability_at.load(std::memory_order_relaxed)
                       ? larecomp::guest::AddressSpace() : nullptr;
    if (!memory) return __imp__rex_sub_82338B68(ctx, base);
    const auto fill = [&] { return ReadFloat(memory, object + kAbilityFill); };
    float before = 0.0f;
    {
        std::lock_guard<std::mutex> lock(g_watch.mutex);
        SettleCharges(memory, object);
        before = fill();
    }
    __imp__rex_sub_82338B68(ctx, base);
    std::lock_guard<std::mutex> lock(g_watch.mutex);
    const int32_t now = static_cast<int32_t>(GuestRead32(memory, object + kAbilityCharges));
    if (g_watch.ability_at.load() == object && now == g_watch.charges.kept() + 1 && before > 0.0f && fill() == 0.0f)
        g_watch.charges.Given(now);
}

extern "C" REX_FUNC(rex_sub_82338E00) {
    const uint32_t object = ctx.r3.u32;
    if (object && object == g_watch.ability_at.load(std::memory_order_relaxed)) {
        if (auto* memory = larecomp::guest::AddressSpace()) {
            std::lock_guard<std::mutex> lock(g_watch.mutex);
            SettleCheats(memory);
            SettleCharges(memory, object);
        }
    }
    __imp__rex_sub_82338E00(ctx, base);
}

extern "C" REX_FUNC(sub_82242848) {
    const uint32_t watched = g_watch.ability_at.load(std::memory_order_relaxed);
    auto* memory = watched ? larecomp::guest::AddressSpace() : nullptr;
    if (!memory) return __imp__sub_82242848(ctx, base);
    std::lock_guard<std::mutex> lock(g_watch.mutex);
    SettleCharges(memory, watched);
    __imp__sub_82242848(ctx, base);
    g_watch.charges.Given(static_cast<int32_t>(GuestRead32(memory, watched + kAbilityCharges)));
}

// A new collider at the address of the last one starts anew.
extern "C" REX_FUNC(rex_sub_8259CAA8) {
    uint32_t object = ctx.r3.u32;
    if (object) g_watch.collider_at.compare_exchange_strong(object, 0);
    __imp__rex_sub_8259CAA8(ctx, base);
}
extern "C" REX_FUNC(rex_sub_8259BC48) {
    AroundMotion(ctx.r3.u32, [&] { __imp__rex_sub_8259BC48(ctx, base); });
}
extern "C" REX_FUNC(rex_sub_8259C108) {
    AroundMotion(ctx.r3.u32, [&] { __imp__rex_sub_8259C108(ctx, base); });
}
extern "C" REX_FUNC(rex_sub_8259C138) {
    AroundMotion(ctx.r3.u32, [&] { __imp__rex_sub_8259C138(ctx, base); });
}
extern "C" REX_FUNC(rex_sub_8259C178) {
    AroundMotion(ctx.r3.u32, [&] { __imp__rex_sub_8259C178(ctx, base); });
}
extern "C" REX_FUNC(rex_sub_8259D100) {
    AroundMotion(ctx.r3.u32, [&] { __imp__rex_sub_8259D100(ctx, base); });
}
extern "C" REX_FUNC(rex_sub_8259EC10) {
    AroundMotion(ctx.r3.u32, [&] { __imp__rex_sub_8259EC10(ctx, base); });
}

// The places that set or clear kNoDamage.
#define LARECOMP_SETS_NO_DAMAGE(name)      \
    extern "C" REX_FUNC(name) {            \
        __imp__##name(ctx, base);          \
        TakeNoDamage();                    \
    }
LARECOMP_SETS_NO_DAMAGE(sub_82215478)
LARECOMP_SETS_NO_DAMAGE(sub_82215498)
LARECOMP_SETS_NO_DAMAGE(rex_sub_82254ED0)
LARECOMP_SETS_NO_DAMAGE(rex_sub_82387B38)
LARECOMP_SETS_NO_DAMAGE(rex_sub_82388340)
LARECOMP_SETS_NO_DAMAGE(rex_sub_8264B2B0)
LARECOMP_SETS_NO_DAMAGE(sub_8269C240)
LARECOMP_SETS_NO_DAMAGE(rex_sub_8269F8C0)
LARECOMP_SETS_NO_DAMAGE(rex_sub_826A6330)
#undef LARECOMP_SETS_NO_DAMAGE

#else  // REXGLUE_HAS_XEO3_TARGET
#include "car_state_watch.h"
namespace larecomp::car_state {
void Check(rex::kernel::GuestAddressSpace*, uint32_t) {}
void Forget() {}
}  // namespace larecomp::car_state
#endif
