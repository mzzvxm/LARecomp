#ifndef REXGLUE_HAS_XEO3_TARGET
// ===========================================================================
// The guard of the game's small-block pools (small_pool_guard.h). sub_821C29A0 calls sub_821DE9D8 with the heap's lock held.
// ===========================================================================

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/small_pool_guard.h"

REX_EXTERN(__imp__rex_sub_821DE9D8);

namespace {

constexpr int kReports = 8;
std::atomic<int> g_reports{0};

uint32_t Read32(const uint8_t* base, uint32_t address) {
    uint32_t value;
    std::memcpy(&value, base + address, sizeof(value));
    return __builtin_bswap32(value);
}

void Write32(uint8_t* base, uint32_t address, uint32_t value) {
    value = __builtin_bswap32(value);
    std::memcpy(base + address, &value, sizeof(value));
}

// The words from `from` up to `to`, both inside one chunk.
std::string Words(const uint8_t* base, uint32_t from, uint32_t to) {
    std::string out = std::format("{:08X}:", from);
    for (uint32_t at = from; at + 4 <= to; at += 4) out += std::format(" {:08X}", Read32(base, at));
    return out;
}

}  // namespace

extern "C" REX_FUNC(rex_sub_821DE9D8) {
    const uint32_t pool = ctx.r3.u32;
    const uint32_t shape = Read32(base, pool + 4);  // two u16: block size, blocks a chunk
    const uint32_t block_bytes = shape >> 16;
    mcla::hooks::GuardPoolTake(
        [base](uint32_t address) { return Read32(base, address); },
        [base](uint32_t address, uint32_t value) { Write32(base, address, value); },
        [base, block_bytes](uint32_t chunk, uint32_t block, uint32_t word) {
            if (g_reports.fetch_add(1, std::memory_order_relaxed) >= kReports) return;
            MC_ERROR("[small-pool] a free list of {}-byte blocks was written over (chunk {:08X}, {} {:08X} holds {:08X}); its other free "
                     "blocks are left unused; please send this log to the developers",
                     block_bytes, chunk, block ? "block" : "head", block ? block : chunk + mcla::hooks::kPoolChunkHead, word);
            if (!block) return;
            // The block before it, which may have run over, and what follows. A freed block holds DD bytes after its first word.
            const uint32_t first = chunk + mcla::hooks::kPoolChunkBlocks;
            const uint32_t from = block - std::min(block - first, 64u);
            const uint32_t to = std::min(block + 64u, chunk + mcla::hooks::kPoolChunkBytes);
            MC_ERROR("[small-pool] before {}", Words(base, from, block));
            MC_ERROR("[small-pool] from it {}", Words(base, block, to));
        },
        pool, block_bytes, shape & 0xFFFFu);
    __imp__rex_sub_821DE9D8(ctx, base);
}
#endif  // REXGLUE_HAS_XEO3_TARGET
