// Engine sound of the other cars, for every car of a 31-player room.
//
// The game keeps 15 mcOpponentAudioEntity objects in a table of {object,
// distance} at 0x8288DF20 (sub_82365108 builds it, sub_82365218 frees it). A
// car that is not the local player's takes a free one when it is created
// (sub_82365298) and gives it back when it goes away (sub_82365350). With all
// 15 taken sub_82365298 returns 0, the car keeps it at +16, and its next update
// reads it without a test (sub_822A1058 calls sub_8234A370, which reads
// +0x7A1). That is the 16th other car, so the 17th player of a room crashed
// every game in it.
//
// Here 15 more objects of the same kind sit next to the game's table: 30, one
// per remote player of the largest room. The game's own objects are taken
// first, so a room of 16 or fewer behaves as before. The full engine sound
// (one of 7 PLAYER_WAVESHAPER effects) still goes to the 7 nearest cars, which
// is what sub_82365760 does each frame; it picks them among all 30 now.
//
// The table is used by those five functions only.
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_log.h"

REX_EXTERN(__imp__rex_sub_82365108);
REX_EXTERN(__imp__rex_sub_82365218);
REX_EXTERN(rex_sub_821C8F08);  // lock
REX_EXTERN(rex_sub_821C8F70);  // unlock
REX_EXTERN(rex_sub_82130528);  // game allocator
REX_EXTERN(rex_sub_82346C08);  // base constructor of the object
REX_EXTERN(rex_sub_8271E618);  // its occlusion group
REX_EXTERN(rex_sub_821C9790);  // (string, 0) -> hash
REX_EXTERN(rex_sub_8214A200);  // (categories, hash) -> category
REX_EXTERN(rex_sub_82387A18);  // is this an online session
REX_EXTERN(rex_sub_823653F0);  // take one of the 7 effects, 0 if none
REX_EXTERN(rex_sub_823654B0);  // give an effect back

namespace {

constexpr uint32_t kTable = 0x8288DF20;  // 15 x {object, distance}
constexpr uint32_t kStride = 8;
constexpr uint32_t kLock = 0x8288DF98;
constexpr uint32_t kInUse = 0x8288DED8;     // count of objects taken
constexpr uint32_t kListener = 0x8286CFF0;  // x, y, z

constexpr size_t kGameObjects = 15;
constexpr size_t kExtraObjects = 15;
constexpr size_t kObjects = kGameObjects + kExtraObjects;
constexpr size_t kNearest = 7;  // cars that get an effect

constexpr uint32_t kObjectSize = 0x7B0;
constexpr uint32_t kVtable = 0x8204859C;       // mcOpponentAudioEntity
constexpr uint32_t kVtableInner = 0x8204857C;  // its part at +16
constexpr uint32_t kCategories = 0x82834D90;
constexpr uint32_t kCategoryName = 0x8204855C;  // "OPPONENT_VEHICLES_ENGINE"

constexpr uint32_t kObjInner = 16;
constexpr uint32_t kObjPosition = 80;
constexpr uint32_t kObjCar = 132;  // 0 = free
constexpr uint32_t kObjEffect = 1280;
constexpr uint32_t kObjCategory = 1696;

constexpr uint32_t kMethodDelete = 0;
constexpr uint32_t kMethodAssign = 12;
constexpr uint32_t kMethodEffectChanged = 112;

constexpr uint32_t kFrameSize = 128;
constexpr float kFreeDistance = 100000000.0f;

// Guest addresses of the extra objects. Changed only under the game's lock.
std::array<uint32_t, kExtraObjects> g_extra{};
bool g_full_logged = false;

uint32_t Load32(const uint8_t* base, uint32_t ea) {
    uint32_t v;
    std::memcpy(&v, base + ea, sizeof(v));
    return __builtin_bswap32(v);
}

void Store32(uint8_t* base, uint32_t ea, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(base + ea, &v, sizeof(v));
}

float LoadFloat(const uint8_t* base, uint32_t ea) {
    const uint32_t v = Load32(base, ea);
    float f;
    std::memcpy(&f, &v, sizeof(f));
    return f;
}

uint32_t ObjectAt(const uint8_t* base, size_t i) {
    return i < kGameObjects ? Load32(base, kTable + kStride * uint32_t(i)) : g_extra[i - kGameObjects];
}

// A stack frame for the calls below, closed at the end of the scope.
class Frame {
public:
    Frame(PPCContext& ctx, uint8_t* base) : ctx_(ctx), r1_(ctx.r1), lr_(ctx.lr) {
        ctx.r1.u64 = r1_.u32 - kFrameSize;
        Store32(base, ctx.r1.u32, r1_.u32);
    }
    ~Frame() {
        ctx_.r1 = r1_;
        ctx_.lr = lr_;
    }
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;

private:
    PPCContext& ctx_;
    PPCRegister r1_;
    decltype(PPCContext::lr) lr_;
};

void Lock(PPCContext& ctx, uint8_t* base) {
    ctx.r3.u64 = kLock;
    rex_sub_821C8F08(ctx, base);
}

void Unlock(PPCContext& ctx, uint8_t* base) {
    ctx.r3.u64 = kLock;
    rex_sub_821C8F70(ctx, base);
}

void CallMethod(PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t offset) {
    ctx.r3.u64 = object;
    rex::ppc::ResolveFunction(Load32(base, Load32(base, object) + offset))(ctx, base);
}

// One object, built the way sub_82365108 builds its own.
uint32_t NewObject(PPCContext& ctx, uint8_t* base) {
    ctx.r3.u64 = kObjectSize;
    rex_sub_82130528(ctx, base);
    const uint32_t object = ctx.r3.u32;
    if (object == 0) return 0;
    rex_sub_82346C08(ctx, base);
    Store32(base, object, kVtable);
    Store32(base, object + kObjInner, kVtableInner);
    ctx.r3.u64 = object + kObjInner;
    rex_sub_8271E618(ctx, base);
    ctx.r3.u64 = kCategoryName;
    ctx.r4.u64 = 0;
    rex_sub_821C9790(ctx, base);
    ctx.r4.u64 = ctx.r3.u64;
    ctx.r3.u64 = kCategories;
    rex_sub_8214A200(ctx, base);
    Store32(base, object + kObjCategory, ctx.r3.u32);
    return object;
}

}  // namespace

// Builds the objects.
extern "C" REX_FUNC(rex_sub_82365108) {
    __imp__rex_sub_82365108(ctx, base);
    size_t built = 0;
    {
        Frame frame(ctx, base);
        Lock(ctx, base);
        for (uint32_t& object : g_extra) {
            object = NewObject(ctx, base);
            built += object != 0;
        }
        g_full_logged = false;
        Unlock(ctx, base);
    }
    LARECOMP_APP_INFO("[opponent-audio] engine sound for {} other cars", kGameObjects + built);
}

// Frees them.
extern "C" REX_FUNC(rex_sub_82365218) {
    {
        Frame frame(ctx, base);
        Lock(ctx, base);
        for (uint32_t& object : g_extra) {
            if (object != 0) {
                ctx.r4.u64 = 1;
                CallMethod(ctx, base, object, kMethodDelete);
            }
            object = 0;
        }
        Unlock(ctx, base);
    }
    __imp__rex_sub_82365218(ctx, base);
}

// r3 = car; returns an object that is now the car's, or 0.
extern "C" REX_FUNC(rex_sub_82365298) {
    const uint64_t car = ctx.r3.u64;
    uint32_t object = 0;
    bool log_full = false;
    {
        Frame frame(ctx, base);
        Lock(ctx, base);
        for (size_t i = 0; i < kObjects && object == 0; ++i) {
            const uint32_t candidate = ObjectAt(base, i);
            if (candidate != 0 && Load32(base, candidate + kObjCar) == 0) object = candidate;
        }
        if (object != 0) {
            rex_sub_82387A18(ctx, base);
            ctx.r5.u64 = ctx.r3.u64;
            ctx.r4.u64 = car;
            CallMethod(ctx, base, object, kMethodAssign);
            Store32(base, kInUse, Load32(base, kInUse) + 1);
        } else if (!g_full_logged) {
            g_full_logged = log_full = true;
        }
        Unlock(ctx, base);
    }
    if (log_full) LARECOMP_APP_ERROR("[opponent-audio] no engine sound left for another car");
    ctx.r3.u64 = object;
}

// r3 = an object its car no longer uses.
extern "C" REX_FUNC(rex_sub_82365350) {
    const uint32_t object = ctx.r3.u32;
    if (object == 0) return;
    Frame frame(ctx, base);
    Lock(ctx, base);
    for (size_t i = 0; i < kObjects; ++i) {
        if (ObjectAt(base, i) != object) continue;
        Store32(base, kInUse, Load32(base, kInUse) - 1);
        break;
    }
    Unlock(ctx, base);
}

// Each frame: the effects go to the cars nearest to the listener.
extern "C" REX_FUNC(rex_sub_82365760) {
    struct Entry {
        float distance;
        uint32_t object;
    };
    std::array<Entry, kObjects> entries;
    size_t count = 0;
    const float x = LoadFloat(base, kListener);
    const float y = LoadFloat(base, kListener + 4);
    const float z = LoadFloat(base, kListener + 8);
    for (size_t i = 0; i < kObjects; ++i) {
        const uint32_t object = ObjectAt(base, i);
        if (object == 0) continue;
        float distance = kFreeDistance;
        if (Load32(base, object + kObjCar) != 0) {
            const float dx = LoadFloat(base, object + kObjPosition) - x;
            const float dy = LoadFloat(base, object + kObjPosition + 4) - y;
            const float dz = LoadFloat(base, object + kObjPosition + 8) - z;
            distance = dx * dx + (dz * dz + dy * dy);
            if (!(distance < kFreeDistance)) distance = kFreeDistance;  // also when it is not a number
        }
        entries[count++] = {distance, object};
    }
    std::stable_sort(entries.begin(), entries.begin() + count,
                     [](const Entry& a, const Entry& b) { return a.distance < b.distance; });

    Frame frame(ctx, base);
    for (size_t i = kNearest; i < count; ++i) {
        const uint32_t object = entries[i].object;
        const uint32_t effect = Load32(base, object + kObjEffect);
        if (effect == 0) continue;
        ctx.r3.u64 = effect;
        rex_sub_823654B0(ctx, base);
        Store32(base, object + kObjEffect, 0);
        CallMethod(ctx, base, object, kMethodEffectChanged);
    }
    for (size_t i = 0; i < std::min(kNearest, count); ++i) {
        const uint32_t object = entries[i].object;
        if (Load32(base, object + kObjCar) == 0 || Load32(base, object + kObjEffect) != 0) continue;
        rex_sub_823653F0(ctx, base);
        const uint32_t effect = ctx.r3.u32;
        Store32(base, object + kObjEffect, effect);
        if (effect != 0) CallMethod(ctx, base, object, kMethodEffectChanged);
    }
}

#endif  // REXGLUE_HAS_XEO3_TARGET
