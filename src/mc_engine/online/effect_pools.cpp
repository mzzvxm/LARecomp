// Particle effects for a race of 31.
//
// How the game does it (IDB): the particle manager (0x8286ECCC) is set up once, in
// sub_822ED428, with 2500 particles and 250 effects (an effect is one emitter: the smoke
// of a checkpoint, the spray of a wheel). A new effect takes one of the 250 and an
// effect that emits takes particles from the 2500; with none left the game goes on
// without. On a wet road every wheel throws spray, so 31 cars use up both. A checkpoint
// asks for its smoke every update until it gets it: it showed late, not at all, or went
// out for a moment when its smoke got no new particles.
//
// Here both are as much larger as the race is. The blocks are not taken from the game's
// heap, which has no room to spare; the lists in them are built by the game.
//
// Damaged cars also smoke, for long, so a race can still fill any size. The last part of
// both is therefore left for the checkpoints: other effects see them as already empty.
// With no more racers than the game was made for, single player included, the other
// effects get the 2500 and 250 of the game and look as they always did.

#include "race_data_extra.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/guest_memory.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <cstring>

#include "larecomp_guest.h"
#include "larecomp_log.h"

REX_EXTERN(__imp__rex_sub_8247FF88);
REX_EXTERN(__imp__rex_sub_8247F100);
REX_EXTERN(__imp__rex_sub_824800C0);
REX_EXTERN(__imp__rex_sub_8247FCF0);
REX_EXTERN(rex_sub_8247D338);  // (pool) links the free particles
REX_EXTERN(rex_sub_8247D480);  // (pool) links the free effects
REX_EXTERN(rex_sub_8247EB10);  // (effect) constructor

namespace {

constexpr uint32_t kParticles = 2500, kParticleSize = 464;
constexpr uint32_t kEffects = 250, kEffectSize = 720;
constexpr uint32_t kPoolBlock = 96, kPoolCount = 112;              // of a pool
constexpr uint32_t kParticlePool = 144, kEffectPool = 416;         // of the manager
constexpr uint32_t kArrayHeader = 16;                              // the count, before the first effect

uint32_t g_particles = 0, g_effects = 0;  // the blocks made here

uint32_t Rd32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, larecomp::guest::Membase() + a, 4);
    return __builtin_bswap32(v);
}
void Wr32(uint32_t a, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(larecomp::guest::Membase() + a, &v, 4);
}

constexpr uint32_t Sized(uint32_t count) {
    using namespace race_data_extra;
    return count * kMaxRacers / kGameRacers;
}

constexpr uint32_t kReserved = 8;  // one in this many is for the checkpoints
constexpr uint32_t kRace = 0x8286EBF8, kRaceRacers = 8 + 3080;  // the race that runs, 0 for none

// How many of the `Sized(stock)` are out of reach for the effects that are not of a checkpoint.
uint32_t Kept(uint32_t stock) {
    const uint32_t race = Rd32(kRace);
    const bool crowd = race && int32_t(Rd32(race + kRaceRacers)) > race_data_extra::kGameRacers;
    return crowd ? Sized(stock) / kReserved : Sized(stock) - stock;
}

constexpr uint32_t kManagerEffectsUsed = 524, kManagerEffectCount = 528;
constexpr uint32_t kEffectRule = 136, kRuleName = 248;
constexpr uint32_t kEmitterFreeSlot = 88;          // of the vtable: how many particles are left
constexpr uint32_t kSpriteFree = 0x824BFDC0;       // that function for the emitters of this pool

// The smoke and the light of a checkpoint ("checkpoint_indicator", "checkpoint_ctf_generic", "light_column").
bool OfCheckpoint(uint32_t rule) {
    const uint32_t name = rule ? Rd32(rule + kRuleName) : 0;
    if (name < 0x10000) return false;
    const char* text = reinterpret_cast<const char*>(larecomp::guest::Membase() + name);
    return std::strncmp(text, "checkpoint_", 11) == 0 || std::strcmp(text, "light_column") == 0;
}

// A zeroed block, 0 if there is no room.
uint32_t Block(uint32_t bytes) {
    auto* memory = larecomp::guest::AddressSpace();
    const uint32_t block = memory ? memory->SystemHeapAlloc(bytes, 0x1000) : 0;
    if (block) std::memset(larecomp::guest::Membase() + block, 0, bytes);
    return block;
}

}  // namespace

// The particles: (pool, count).
extern "C" REX_FUNC(rex_sub_8247FF88) {
    const uint32_t pool = ctx.r3.u32, count = Sized(kParticles);
    if (ctx.r4.u32 != count) return __imp__rex_sub_8247FF88(ctx, base);
    if (!g_particles) g_particles = Block(count * kParticleSize);
    if (!g_particles) return __imp__rex_sub_8247FF88(ctx, base);
    Wr32(pool + kPoolBlock, g_particles);
    Wr32(pool + kPoolCount, count);
    rex_sub_8247D338(ctx, base);
    LARECOMP_APP_INFO("[effects] particles: {} -> {}", kParticles, count);
}

// The effects: (pool, count).
extern "C" REX_FUNC(rex_sub_8247F100) {
    const uint32_t pool = ctx.r3.u32, count = Sized(kEffects);
    if (ctx.r4.u32 != kEffects) return __imp__rex_sub_8247F100(ctx, base);
    if (!g_effects) {
        const uint32_t block = Block(kArrayHeader + count * kEffectSize);
        if (!block) return __imp__rex_sub_8247F100(ctx, base);
        g_effects = block + kArrayHeader;
        Wr32(block, count);
    }
    for (uint32_t i = 0; i < count; ++i)
        larecomp::guest::Call<void>(rex_sub_8247EB10, g_effects + i * kEffectSize);
    Wr32(pool + kPoolBlock, g_effects);
    Wr32(pool + kPoolCount, count);
    larecomp::guest::Call<void>(rex_sub_8247D480, pool);
    LARECOMP_APP_INFO("[effects] effects: {} -> {}", kEffects, count);
}

// The manager's destructor gives the blocks back to the game's heap: not these.
extern "C" REX_FUNC(rex_sub_824800C0) {
    const uint32_t manager = ctx.r3.u32;
    if (g_particles && Rd32(manager + kParticlePool + kPoolBlock) == g_particles)
        Wr32(manager + kParticlePool + kPoolBlock, 0);
    if (g_effects && Rd32(manager + kEffectPool + kPoolBlock) == g_effects)
        Wr32(manager + kEffectPool + kPoolBlock, 0);
    __imp__rex_sub_824800C0(ctx, base);
}

// A new effect: (manager, rule, ...) -> effect, 0 with none left.
extern "C" REX_FUNC(rex_sub_8247FCF0) {
    const uint32_t manager = ctx.r3.u32, count = Rd32(manager + kManagerEffectCount);
    const uint32_t kept = count == Sized(kEffects) ? Kept(kEffects) : 0;
    if (Rd32(manager + kManagerEffectsUsed) + kept >= count && !OfCheckpoint(ctx.r4.u32)) {
        ctx.r3.u64 = 0;
        return;
    }
    __imp__rex_sub_8247FCF0(ctx, base);
}

// 0x824B3F04 in sub_824B3B18, where an effect emits: r3 = the particles left, which limits
// how many it emits; r21 = the emitter's rule, r22 = the effect.
void EffectPools_824B3F04(PPCRegister& r3, PPCRegister& r21, PPCRegister& r22) {
    if (Rd32(Rd32(r21.u32) + kEmitterFreeSlot) != kSpriteFree || OfCheckpoint(Rd32(r22.u32 + kEffectRule))) return;
    const int32_t left = r3.s32 - int32_t(Kept(kParticles));
    r3.s64 = left > 0 ? left : 0;
}

// 0x822ED458 (li r4,2500) in sub_822ED428: r4 = the particles, also the length of the
// manager's list of particles to draw.
void EffectPools_822ED458(PPCRegister& r4) { r4.u64 = Sized(kParticles); }

#else
#include <rex/ppc/context.h>
void EffectPools_822ED458(PPCRegister&) {}
void EffectPools_824B3F04(PPCRegister&, PPCRegister&, PPCRegister&) {}
#endif
