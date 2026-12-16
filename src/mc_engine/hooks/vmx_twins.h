#pragma once
//
// Host versions of pure VMX leaf functions of the game (used by hooks/host_helpers.cpp).
//
// A recompiled vector function keeps every guest register in the context (memory): each intermediate vector is
// stored to `ctx.vN` and loaded again, and every load swaps its bytes through a shuffle table. The versions here
// run the SAME operations in the SAME order (the same simde / rex::ppc intrinsics the generated code calls, with the
// same operand order, so every rounding, NaN and flush-to-zero case comes out the same) but keep the values in host
// registers. They read guest memory only; nothing is written, so a decline at any point is harmless: the recompiled
// function then runs from the start.
//
// Mem::bad is set when a read would touch anything but plain guest RAM (the physical window at 0xE0000000 and the
// register blocks near 0x7FC80000 are reached differently by the recompiled code): the caller then declines.
//
//   HullTest  rex_sub_821747E8(r3 index list, r4 count, r5 vector table, r6 hull set, r8 flag): the visibility test the
//             game's culling (822DF960) calls. A first block of six plane tests (only when the flag's low byte is set)
//             that returns 0 when any dot product is positive; then, for each listed hull, groups of four planes:
//             a hull whose every group has a plane with a positive dot product rejects, a hull with no such group
//             returns 0 at once; 255 when every hull rejected (or none was listed).
//
// Needs the SDK headers (rex/ppc/dot_product.h, simde); the unit test (host_helpers_test.cpp) compiles it with the
// game's recompiled function as the oracle.
//
#include <rex/ppc/dot_product.h>
#include <simde/x86/sse.h>
#include <simde/x86/sse2.h>
#include <simde/x86/ssse3.h>
#include <simde/x86/sse4.1.h>

#include <cstdint>
#include <cstring>

#include "host_helpers.h"

namespace vmx_twins {

// Guest memory reads, big-endian like the recompiled code's. `bad` latches the first read outside plain guest RAM.
struct Mem {
    const uint8_t* base;
    bool bad = false;

    uint32_t U32(uint32_t a) {
        if (!host_helpers::PlainRange(a, 4)) {
            bad = true;
            return 0;
        }
        uint32_t v;
        std::memcpy(&v, base + a, 4);
        return __builtin_bswap32(v);
    }
    // lvx128: the 16-byte aligned quad at `a`, bytes reversed (the host lane order the recompiled code uses).
    simde__m128 V(uint32_t a) {
        a &= ~0xFu;
        if (!host_helpers::PlainRange(a, 16)) {
            bad = true;
            return simde_mm_setzero_ps();
        }
        const simde__m128i raw = simde_mm_loadu_si128(reinterpret_cast<const simde__m128i*>(base + a));
        const simde__m128i rev = simde_mm_setr_epi8(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0);
        return simde_mm_castsi128_ps(simde_mm_shuffle_epi8(raw, rev));
    }
};

// cr6.lt of `cmpeq_epi32(mask, all ones)` + SetFromMask(.., 0xF): every lane of the compare mask is set.
inline bool AllLanes(simde__m128i mask) {
    const simde__m128i ones = simde_mm_set1_epi32(-1);
    return simde_mm_movemask_ps(simde_mm_castsi128_ps(simde_mm_cmpeq_epi32(mask, ones))) == 0xF;
}
inline simde__m128i Gt0(simde__m128 v) { return simde_mm_castps_si128(simde_mm_cmpgt_ps(v, simde_mm_setzero_ps())); }

// rex_sub_821747E8. `set_flush` is the recompiled code's ctx.fpscr.SetFlushMode(ctx.vscr.nj), called where the original calls it
// (before the first dot product of the first block and of every group). Returns the value of r3 (0 or 255).
template <class SetFlush>
inline uint32_t HullTest(Mem& m, uint32_t r3, int32_t r4, uint32_t r5, uint32_t r6, uint32_t r8, SetFlush&& set_flush) {
    using rex::ppc::Vmsum4fp128;
    if ((r8 & 0xFF) != 0) {
        const uint32_t i2 = m.U32(r6 + 8u) << 4;
        const uint32_t i1 = m.U32(r6 + 4u) << 4;
        const uint32_t i0 = m.U32(r6 + 0u) << 4;
        const simde__m128 v61 = m.V(r6 + 160u);
        const simde__m128 v60 = m.V(r6 + 144u);
        const simde__m128 v59 = m.V(i2 + r5);
        const simde__m128 v58 = m.V(i1 + r5);
        set_flush();
        const simde__m128 v57 = Vmsum4fp128(v61, v59);
        const simde__m128 v56 = Vmsum4fp128(v60, v58);
        const simde__m128 v55 = m.V(i0 + r5);
        const simde__m128 v54 = m.V(r6 + 128u);
        const simde__m128 v53 = Vmsum4fp128(v54, v55);
        const simde__m128i any1 = simde_mm_or_si128(simde_mm_or_si128(Gt0(v56), Gt0(v57)), Gt0(v53));
        if (AllLanes(any1)) return 0;
        const uint32_t i5 = m.U32(r6 + 20u) << 4;
        const uint32_t i4 = m.U32(r6 + 16u) << 4;
        const uint32_t i3 = m.U32(r6 + 12u) << 4;
        const simde__m128 v46 = m.V(r6 + 208u);
        const simde__m128 v45 = m.V(r6 + 192u);
        const simde__m128 v44 = m.V(i5 + r5);
        const simde__m128 v43 = m.V(i4 + r5);
        const simde__m128 v42 = Vmsum4fp128(v46, v44);
        const simde__m128 v41 = Vmsum4fp128(v45, v43);
        const simde__m128 v40 = m.V(i3 + r5);
        const simde__m128 v39 = m.V(r6 + 176u);
        const simde__m128 v38 = Vmsum4fp128(v39, v40);
        const simde__m128i any2 = simde_mm_or_si128(simde_mm_or_si128(Gt0(v41), Gt0(v42)), Gt0(v38));
        if (AllLanes(any2)) return 0;
    }
    if (r4 <= 0) return 255;
    for (int32_t i = 0; i < r4; ++i, r3 += 4u) {
        const uint32_t entry = m.U32(r3) * 400u + r6;
        const int32_t n = static_cast<int32_t>(m.U32(entry + 384u));
        if (n <= 0) return 0;
        uint32_t planes = entry + 160u;  // r10: four planes end at planes + 16
        uint32_t idx = entry + 72u;      // r11: four vector indices end at idx + 4
        bool rejected = false;
        for (int32_t j = 0; j < n; j += 4, idx += 16u, planes += 64u) {
            const uint32_t i3 = m.U32(idx + 4u) << 4;
            const uint32_t i2 = m.U32(idx + 0u) << 4;
            const uint32_t i1 = m.U32(idx - 4u) << 4;
            const uint32_t i0 = m.U32(idx - 8u) << 4;
            const simde__m128 v62 = m.V(planes);
            const simde__m128 v61 = m.V(planes + 16u);
            const simde__m128 v60 = m.V(planes - 16u);
            const simde__m128 v59 = m.V(planes - 32u);
            const simde__m128 v58 = m.V(i3 + r5);
            const simde__m128 v57 = m.V(i2 + r5);
            set_flush();
            const simde__m128 v56 = Vmsum4fp128(v61, v58);
            const simde__m128 v55 = m.V(i1 + r5);
            const simde__m128 v54 = Vmsum4fp128(v62, v57);
            const simde__m128 v53 = m.V(i0 + r5);
            const simde__m128 v52 = Vmsum4fp128(v60, v55);
            const simde__m128 v51 = Vmsum4fp128(v59, v53);
            const simde__m128 v50 = simde_mm_max_ps(v54, v56);
            const simde__m128 v49 = simde_mm_max_ps(v51, v52);
            const simde__m128 v48 = simde_mm_max_ps(v49, v50);
            if (simde_mm_movemask_ps(simde_mm_cmpgt_ps(v48, simde_mm_setzero_ps())) == 0xF) {
                rejected = true;
                break;
            }
        }
        if (!rejected) return 0;
    }
    return 255;
}

}  // namespace vmx_twins
