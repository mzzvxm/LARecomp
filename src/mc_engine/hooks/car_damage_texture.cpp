// The car damage texture: see car_damage_texture.h.
//
// Threads. The damage draw runs on the game's draw thread and reads the
// pointer, then uses the texture; the destructor runs on a streaming thread.
// The draw holds g_draw for as long as it uses the texture. The destructor
// first marks the texture dead under the registry's lock, so no later draw or
// set-up can take it, and if a damage object already holds it, takes g_draw
// before it clears the pointer and lets the texture be destroyed. Only a dying
// texture that a damage object holds ever waits, and the wait is bounded: a
// draw takes far less, and a stuck one must not stop streaming.

#include "car_damage_texture.h"
#include "mc_engine/decals/decals.h"
#include "car_damage_texture_hooks.h"

#include <chrono>
#include <mutex>

#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "hooks_internal.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"

namespace {

struct GuestMemory {
    uint8_t* base;
    uint32_t Read(uint32_t address) const { return ReadGuestU32(base, address); }
    void Write(uint32_t address, uint32_t value) const {
        for (int i = 0; i < 4; ++i)
            base[address + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
    }
    bool Readable(uint32_t address) const {
        if (address < 0x10000u || (address & 3u) != 0) return false;
        auto* memory = larecomp::guest::AddressSpace();
        auto* heap = memory ? memory->LookupHeap(address) : nullptr;
        uint32_t protect = 0;
        return heap && heap->QueryProtect(address, &protect) && (protect & rex::kernel::kMemoryProtectRead) != 0;
    }
};

mc::car_damage::Registry g_registry;
std::recursive_timed_mutex g_draw;
thread_local uint32_t g_car = 0;  // the car whose parts are being drawn

}  // namespace

namespace mc::car_damage {

void TextureDestroying(uint8_t* base, uint32_t texture) {
    {
        const auto guard = g_registry.Guard();
        if (!g_registry.Dying(texture)) return;
    }
    std::unique_lock draw(g_draw, std::defer_lock);
    if (!draw.try_lock_for(std::chrono::milliseconds(200))) {
        LARECOMP_APP_WARN("[car damage] a draw did not end in 200 ms; clearing texture {:#010x} under it", texture);
    }
    GuestMemory mem{base};
    const auto guard = g_registry.Guard();
    if (const int cleared = g_registry.Clear(mem, texture)) {
        LARECOMP_APP_INFO("[car damage] texture {:#010x} destroyed while {} damage object(s) pointed at it: cleared", texture,
                          cleared);
    }
}

void TextureConstructed(uint32_t texture) {
    const auto guard = g_registry.Guard();
    g_registry.Constructed(texture);
}

}  // namespace mc::car_damage

REX_EXTERN(__imp__rex_sub_823095A8);  // the damage object is built with its texture
extern "C" REX_FUNC(rex_sub_823095A8) {
    const uint32_t object = ctx.r3.u32;
    __imp__rex_sub_823095A8(ctx, base);
    GuestMemory mem{base};
    const auto guard = g_registry.Guard();
    g_registry.Add(mem, object);
}

REX_EXTERN(__imp__rex_sub_82309FE8);  // damage object destructor
extern "C" REX_FUNC(rex_sub_82309FE8) {
    {
        const auto guard = g_registry.Guard();
        g_registry.Remove(ctx.r3.u32);
    }
    __imp__rex_sub_82309FE8(ctx, base);
}

REX_EXTERN(__imp__rex_sub_8235AC78);  // a car's part draws, the damage one among them
extern "C" REX_FUNC(rex_sub_8235AC78) {
    const uint32_t previous = g_car;
    g_car = ctx.r3.u32;
    larecomp::decals::ModelSeen(base, g_car);
    __imp__rex_sub_8235AC78(ctx, base);
    g_car = previous;
}

REX_EXTERN(__imp__rex_sub_82309238);  // damage draw
extern "C" REX_FUNC(rex_sub_82309238) {
    const std::lock_guard draw(g_draw);
    {
        const uint32_t object = ctx.r3.u32, car = g_car;
        GuestMemory mem{base};
        const auto guard = g_registry.Guard();
        const bool known = car && mem.Read(car + 1020) == object;
        g_registry.Renew(mem, object, known ? mc::car_damage::TypeTexture(mem, car, object) : 0, known);
    }
    __imp__rex_sub_82309238(ctx, base);
}
