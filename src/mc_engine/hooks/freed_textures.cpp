// Slots that hold a destroyed texture: see freed_textures.h.
//
// Threads. Slots are filled on the render thread; textures are destroyed on a
// streaming thread. g_mutex covers taking the old texture out of a slot, with its
// count going down, and the emptying, so no slot is released after its texture is
// gone. A bind of what the slot already holds changes nothing and takes no lock.
// Nothing under the lock destroys an object: a release that would, which can
// reach the game's own locks, runs after it.

#include "freed_textures.h"
#include "freed_textures_hooks.h"

#include <atomic>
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
    bool Writable(uint32_t address) const {
        if (address < 0x10000u || (address & 3u) != 0) return false;
        auto* memory = larecomp::guest::AddressSpace();
        auto* heap = memory ? memory->LookupHeap(address) : nullptr;
        uint32_t protect = 0, state = 0;
        constexpr uint32_t kBoth = rex::kernel::kMemoryProtectRead | rex::kernel::kMemoryProtectWrite;
        return heap && heap->QueryProtect(address, &protect, &state) &&
               mc::freed_textures::PageUsable(protect, state, kBoth, rex::kernel::kMemoryAllocationCommit);
    }
};

mc::freed_textures::Registry g_registry;
std::mutex g_mutex;
std::atomic<int> g_stale_reported{0};

}  // namespace

namespace mc::freed_textures {

void TextureDestroying(uint8_t* base, uint32_t texture) {
    GuestMemory mem{base};
    const std::lock_guard lock(g_mutex);
    if (const int emptied = g_registry.Dying(mem, texture)) {
        LARECOMP_APP_INFO("[textures] {:#010x} destroyed while {} slot(s) held it: emptied", texture, emptied);
    }
}

}  // namespace mc::freed_textures

REX_EXTERN(__imp__rex_sub_821CE0D8);  // atomic increment of the word at r3
REX_EXTERN(__imp__rex_sub_821CE100);  // atomic decrement, returns the new value
REX_EXTERN(__imp__rex_sub_82177A08);  // Release: destroys the object at zero
REX_EXTERN(__imp__rex_sub_82189CE0);  // grcEffect::SetTexture

// The game's function releases the slot's old texture and stores the new one.
// Here the old one is taken out first, under the lock, so the game's function
// stores into an empty slot and releases nothing.
extern "C" REX_FUNC(rex_sub_82189CE0) {
    GuestMemory mem{base};
    const uint32_t texture = ctx.r6.u32;
    const uint32_t slot = mc::freed_textures::Slot(mem, ctx.r4.u32, ctx.r5.u32);
    if (!slot || mem.Read(slot) == texture) return __imp__rex_sub_82189CE0(ctx, base);
    const uint64_t argument = ctx.r3.u64;
    uint32_t destroy = 0;
    {
        const std::lock_guard lock(g_mutex);
        g_registry.Bound(mem, slot, texture);
        if (const uint32_t old = mem.Read(slot)) {
            if (mc::freed_textures::Releasable(mem, old)) {
                ctx.r3.u64 = old + 8;
                __imp__rex_sub_821CE100(ctx, base);
                if (ctx.r3.u32 == 0) {
                    // The last reference: give it back and release it outside the lock.
                    ctx.r3.u64 = old + 8;
                    __imp__rex_sub_821CE0D8(ctx, base);
                    destroy = old;
                }
            } else if (g_stale_reported.fetch_add(1) < 8) {
                LARECOMP_APP_WARN("[textures] slot {:#010x} held {:#010x}, which is not a texture (it starts {:#010x}): not released",
                                  slot, old, mem.Writable(old) ? mem.Read(old) : 0);
            }
            mem.Write(slot, 0);
        }
        ctx.r3.u64 = argument;
        __imp__rex_sub_82189CE0(ctx, base);
    }
    if (destroy) {
        const uint64_t result = ctx.r3.u64;
        ctx.r3.u64 = destroy;
        __imp__rex_sub_82177A08(ctx, base);
        ctx.r3.u64 = result;
    }
}
