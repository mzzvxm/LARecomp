// A texture is not filled from a picture that got no pixels (see picture_copy_guard.h).
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <atomic>
#include <mutex>

#include "larecomp_log.h"
#include "picture_copy_guard.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__grcTextureXenon_Copy);  // r3 the texture, r4 the picture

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
};

std::atomic<int> g_planted{0};
std::mutex g_sizes_lock;
mcla::hooks::picture_copy::Sizes g_sizes;

}  // namespace

extern "C" REX_FUNC(grcTextureXenon_Copy) {
    namespace rule = mcla::hooks::picture_copy;
    GuestMemory mem{base};
    const uint32_t texture = ctx.r3.u32;
    const uint32_t image = ctx.r4.u32;

    // The test of the guard: a large picture arrives without its pixels, as after an allocation that failed. It gets
    // them back after the look, so nothing else that reads the picture is touched and no memory is lost.
    uint32_t taken = 0;
    const int want = larecomp::settings::mcla_test_empty_picture.Get();
    if (want > 0 && image && (mem.Read(image) >> 16) >= 512 && g_planted.load() < want) {
        taken = mem.Read(image + 16);
        mem.Write(image + 16, 0);
        LARECOMP_APP_WARN("[texture] test: took the pixels of a picture ({} of {})", g_planted.fetch_add(1) + 1, want);
    }
    const bool whole = rule::HasPixels(mem, image);
    if (taken) mem.Write(image + 16, taken);

    if (whole) {
        __imp__grcTextureXenon_Copy(ctx, base);
        return;
    }
    rule::CopyColourRange(mem, texture, image);
    const uint32_t size = mem.Read(image);  // u16 width, u16 height
    bool first = false;
    {
        std::lock_guard lock(g_sizes_lock);
        first = g_sizes.First(size >> 16, size & 0xFFFFu);
    }
    if (first)
        LARECOMP_APP_WARN("[texture] the game had no memory for the pixels of a {}x{} picture: its texture is made "
                          "without them",
                          size >> 16, size & 0xFFFFu);
    ctx.r3.u64 = 0;  // the game's answer when it copies nothing
}

#endif  // REXGLUE_HAS_XEO3_TARGET
