// A streamed model is destroyed only through children that are still objects (see drawable_guard.h).
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <atomic>
#include <format>
#include <string>

#include "drawable_guard.h"
#include "freed_textures.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__rex_sub_82324D40);  // rage::rmcDrawable's destructor: r3 the drawable

namespace {

struct GuestMemory {
    uint8_t* base;
    uint32_t Read(uint32_t address) const {
        const uint8_t* p = base + address;
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    }
    void Write(uint32_t address, uint32_t value) const {
        for (int i = 0; i < 4; ++i) base[address + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
    }
    bool Usable(uint32_t address, uint32_t bytes) const {
        auto* memory = larecomp::guest::AddressSpace();
        if (!memory) return true;  // nothing to ask: leave the game as it was
        constexpr uint32_t kBoth = rex::kernel::kMemoryProtectRead | rex::kernel::kMemoryProtectWrite;
        if (bytes == 0 || uint64_t(address) + bytes > 0x100000000ull) return false;
        for (const uint32_t at : {address, address + bytes - 1}) {
            auto* heap = memory->LookupHeap(at);
            uint32_t protect = 0, state = 0;
            if (!heap || !heap->QueryProtect(at, &protect, &state) ||
                !mc::freed_textures::PageUsable(protect, state, kBoth, rex::kernel::kMemoryAllocationCommit))
                return false;
        }
        return true;
    }
    std::string Words(uint32_t address, uint32_t count) const {
        if (!Usable(address, 4 * count)) return "unmapped";
        std::string out;
        for (uint32_t i = 0; i < count; ++i) out += std::format("{}{:08X}", i ? " " : "", Read(address + 4 * i));
        return out;
    }
};

std::atomic<int> g_reported{0};
std::atomic<int> g_planted{0};

// The test of the guard: the word of the crash report in place of a model's first geometry.
void Plant(const GuestMemory& mem, uint32_t drawable) {
    const int want = larecomp::settings::mcla_test_bad_drawable.Get();
    if (want <= 0 || g_planted.load() >= want) return;
    const uint32_t lod = mem.Read(drawable + 8);
    if (!lod || !mem.Usable(lod, 8) || (mem.Read(lod + 4) >> 16) == 0) return;
    const uint32_t model = mem.Read(mem.Read(lod));
    if (!model || !mem.Usable(model, 20) || (mem.Read(model + 8) >> 16) == 0) return;
    const uint32_t slot = mem.Read(model + 4);
    mem.Write(slot, 0x00D28201u);
    LARECOMP_APP_WARN("[drawable] test: planted a bad geometry in the model at {:08X} ({} of {})", drawable,
                      g_planted.fetch_add(1) + 1, want);
}

}  // namespace

extern "C" REX_FUNC(rex_sub_82324D40) {
    const GuestMemory mem{base};
    const uint32_t drawable = ctx.r3.u32;
    if (larecomp::settings::mcla_fix_drawable_guard.Get() && drawable) {
        Plant(mem, drawable);
        mcla::hooks::drawable_guard::ClearBroken(
            mem, drawable, [&](const char* what, uint32_t holder, uint32_t offset, uint32_t value) {
                const int n = g_reported.fetch_add(1);
                if (n >= 16) return;
                LARECOMP_APP_ERROR("[drawable] the model at {:08X} was written over: {} at {:08X} +{} holds {:08X}. It is "
                                   "passed by. Please send this log.",
                                   drawable, what, holder, offset, value);
                // Who wrote there shows in what stands round it.
                LARECOMP_APP_ERROR("[drawable] {:08X}: {}", holder - 64, mem.Words(holder - 64, 16));
                LARECOMP_APP_ERROR("[drawable] {:08X}: {}", holder, mem.Words(holder, 16));
                LARECOMP_APP_ERROR("[drawable] at {:08X}: {}", value, mem.Words(value, 8));
            });
    }
    __imp__rex_sub_82324D40(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET
