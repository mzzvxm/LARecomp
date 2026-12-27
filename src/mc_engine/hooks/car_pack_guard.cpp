// The destructor of a car model's pack is given only textures to release (see car_pack_guard.h).
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <atomic>

#include "car_pack_guard.h"
#include "freed_textures.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"

REX_EXTERN(__imp__rex_sub_823242D0);

namespace {

struct GuestMemory {
    uint8_t* base;
    uint32_t Read(uint32_t address) const {
        const uint8_t* p = base + address;
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    }
    void Write(uint32_t address, uint32_t value) const {
        for (int i = 0; i < 4; ++i)
            base[address + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
    }
    bool Usable(uint32_t address, uint32_t bytes) const {
        auto* memory = larecomp::guest::AddressSpace();
        if (!memory) return true;  // nothing to ask: leave the game as it was
        constexpr uint32_t kBoth = rex::kernel::kMemoryProtectRead | rex::kernel::kMemoryProtectWrite;
        for (const uint32_t at : {address, address + bytes - 1}) {
            auto* heap = memory->LookupHeap(at);
            uint32_t protect = 0, state = 0;
            if (!heap || !heap->QueryProtect(at, &protect, &state) ||
                !mc::freed_textures::PageUsable(protect, state, kBoth, rex::kernel::kMemoryAllocationCommit))
                return false;
        }
        return true;
    }
};

std::atomic<int> g_reported{0};

}  // namespace

// r3 = the pack.
extern "C" REX_FUNC(rex_sub_823242D0) {
    GuestMemory mem{base};
    const uint32_t pack = ctx.r3.u32;
    mcla::hooks::car_pack::ClearBadTextures(mem, pack, [&](uint32_t offset, uint32_t value) {
        if (g_reported.fetch_add(1) >= 8) return;
        // The words round the bad one say whether only it or the whole object was written over.
        uint32_t w[20];
        for (uint32_t i = 0; i < 20; ++i)
            w[i] = mem.Read(pack + 4 * i);
        LARECOMP_APP_WARN(
            "[car-pack] {:08X} +{} holds {:08X}, not a texture: not released. words 0-9 {:08X} {:08X} {:08X} {:08X} {:08X} "
            "{:08X} {:08X} {:08X} {:08X} {:08X}, words 10-19 {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} "
            "{:08X}",
            pack, offset, value, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14],
            w[15], w[16], w[17], w[18], w[19]);
    });
    __imp__rex_sub_823242D0(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET
