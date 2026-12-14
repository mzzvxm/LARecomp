// Car vinyls: the bumper layer caps and the GPU readback window the decal
// texture needs outside the Vinyl Editor.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "settings/larecomp_settings.h"
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/guest_memory.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "hooks.h"
#include "hooks_internal.h"
#include "larecomp_log.h"
#include "../online/online_common.h"  // shared guest-memory helpers (IsGuestPtr, ...)
#include "larecomp_guest.h"

// Vinyl (decal) layer caps. MCLA stores car decals in a fixed 288-slot layer
// array (each layer = 20 bytes) partitioned across 5 surfaces by two parallel
// 5-entry tables in guest .data/.rdata:
//   dword_820510B0 @ 0x820510B0 = per-surface capacity  {64,64,64,16,16}
//   dword_827E9770 @ 0x827E9770 = per-surface start slot {0,64,128,192,208}
// with start[i+1] = start[i] + cap[i]. Every accessor (sub_82393118 &c.) reads
// these live, and the work-area ctor (sub_82370C38) copies the caps + allocates
// per-surface used-buffers of cap[i] bytes ONCE at garage init — so this patch
// must land before the garage is entered (InitHooks, at startup) and requires a
// restart to take effect.
//
// New layout 85/85/86/16/16 (offsets 0/85/170/256/272) sums to exactly 288, so
// it fills the existing array without any reallocation or struct growth. The
// per-surface save COUNT is serialized in bit-width(cap) bits (sub_82395A50 /
// sub_823955C8): 85/86 keep the 7-bit field of 64, and the bumpers stay 16 (5
// bits), so the save/online bitstream layout is byte-identical -> existing
// garage cars still load. Only the raw "UserVinylData" package blob is stored by
// absolute slot; saved packages read shifted until re-saved (garage cars are fine).
void ApplyVinylLayerCaps() {
    if (!larecomp::settings::extra_vinyl_layers.Get()) return;

    auto* rt = REX_RUNTIME();
    if (!rt) return;
    auto* mem = larecomp::guest::AddressSpace(rt);
    if (!mem) return;

    // dword_820510B0 (the capacity table) lives in the XEX read-only data
    // section — the loader maps XEX_SECTION_READONLY_DATA read-only
    // (xex_module.cpp), so a raw store there faults (0xC0000005). Flip the
    // containing page to read/write first. dword_827E9770 is in .data and
    // already writable; unprotecting it too is a harmless no-op. (Switching the
    // base pointer does NOT help — the fault is page protection, not the base.)
    auto make_writable = [&](uint32_t addr) {
        if (auto* heap = mem->LookupHeap(addr)) {
            heap->Protect(addr, 5 * sizeof(uint32_t),
                          rex::kernel::kMemoryProtectRead | rex::kernel::kMemoryProtectWrite);
        }
    };

    auto write_table = [&](uint32_t addr, const uint32_t (&vals)[5]) {
        auto* p = mem->TranslateVirtual<uint8_t*>(addr);
        for (int i = 0; i < 5; ++i) {
            uint32_t v = vals[i];
            p[i * 4 + 0] = (v >> 24) & 0xFF;  // guest memory is big-endian
            p[i * 4 + 1] = (v >> 16) & 0xFF;
            p[i * 4 + 2] = (v >> 8) & 0xFF;
            p[i * 4 + 3] = v & 0xFF;
        }
    };

    // Per-surface caps. IMPORTANT: MCLA's vinyl COMPOSITE pipeline has a hard
    // 64-layers-per-surface limit — the work-area buffers at wa+48 (malloc 256 =
    // 64 dwords) and wa+52 (malloc 64) are fixed-64 and indexed by layer up to
    // cap[surf] (sub_8236EA38), so any surface with cap > 64 overflows them and
    // crashes on the vinyl-layer menu / regen. So top/sides stay at 64. Bumpers
    // (surfaces 3,4) go 16 -> 31: still <= 64 (composite-safe) and still 5-bit
    // (16..31), so the save bitstream stays identical -> fully compatible.
    static constexpr uint32_t kCaps[5]    = {64, 64, 64, 31, 31};   // dword_820510B0
    static constexpr uint32_t kOffsets[5] = {0, 64, 128, 192, 223}; // dword_827E9770

    make_writable(0x820510B0);
    make_writable(0x827E9770);
    write_table(0x820510B0, kCaps);
    write_table(0x827E9770, kOffsets);

    LARECOMP_APP_INFO(
        "[Vinyl] Raised bumper layer caps to 64/64/64/31/31 (composite-safe, save-compatible).");
}

// ===========================================================================
// Vinyl layers: layout and GPU readback
// ===========================================================================
//
// Layout (verified in IDA, default.xex): the current car's vinyl layers live in
// a heap "config block" = *(paint + 132); container = block + 64; the layer
// array starts at container + 2244. 5 surfaces (top, side1, side2, front bumper,
// rear bumper). Per-surface capacity table dword_820510B0 @ 0x820510B0, start-
// offset table dword_827E9770 @ 0x827E9770. Layer slot = array + 20*(offset[s]
// + localIdx); a slot is USED when its u16 shape-id at +16 != 0xFFFF. Each layer
// is a fixed 20-byte struct (half-float pos/scale/rot/skew + packed RGBA + flags)
// — copied verbatim, so a .vgp is lossless within the same game build.

// The vinyl work area, cached by Hook_CacheVinylPaint at the regen entry
// (sub_8236D850).
static std::atomic<uint32_t> g_vinyl_wa{0};

// Windowed GPU readback around vinyl (re)composites. MCLA builds the car's decal
// texture on the CPU from a GPU composite; without readback the CPU reads stale
// physical RAM, so vinyls only show inside the Vinyl Editor. The global readback
// is held on for ~1.5s around each regen (the composite + CPU copy finish well
// within that), then off again -- so racing keeps full performance. The window
// itself is readback_window.cpp's, shared with photo mode.

// Returns whether the guest vinyl composite is still running. The per-frame
// driver sub_8235AC78 advances a state machine on the car-model flags
// (+604/+605/+606/+607/+608/+6486) until they all clear = done, and each stage
// waits on the work-area "stage pending" byte wa+248. The full composite of all
// surfaces/layers spans many frames, so we hold readback until it's actually
// idle instead of a fixed guess. Self-contained (direct guest reads).
static bool VinylCompositeBusy() {
    auto* rt = REX_RUNTIME();
    if (!rt) return false;
    auto* mem = larecomp::guest::AddressSpace(rt);
    if (!mem) return false;
    auto rd8 = [&](uint32_t a) -> uint8_t { return *mem->TranslateVirtual<const uint8_t*>(a); };
    auto is_ptr = [](uint32_t ea) { return ea >= 0x10000u && ea < 0xFFFF0000u; };

    uint32_t wa = g_vinyl_wa.load(std::memory_order_relaxed);
    // wa+248 = a regen stage's GPU work pending; wa+1696 = the composite-busy
    // byte the driver itself gates stages on (sub_8236DB68).
    if (is_ptr(wa) && (rd8(wa + 248) || rd8(wa + 1696))) return true;

    const auto* p = mem->TranslateVirtual<const uint8_t*>(0x8288DCF8);  // current mcCarModel
    uint32_t car = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    if (!is_ptr(car)) return false;
    // Pipeline-stage flags (sub_8235AC78): full +608/+604/+605/+607/+6486 and the
    // partial-update path +606 (sub_8236D2A0, which we don't hook) — polling here
    // catches every composite trigger, including the last surface / rear bumper.
    return rd8(car + 604) || rd8(car + 605) || rd8(car + 606) || rd8(car + 607) ||
           rd8(car + 608) || rd8(car + 6486);
}

// Called from the regen hook: (re)arm the readback window.
static void ArmVinylReadbackWindow() {
    if (!larecomp::settings::vinyl_auto_readback.Get()) return;
    // Generous bridge until the state machine spins up; TickVinylReadbackWindow
    // then keeps it alive for as long as the composite actually runs.
    HoldGlobalReadback(ReadbackClient::kVinyl, 2'000'000'000LL);  // +2s
}

// Called every frame from Patch_DeltaTimePre. Runs regardless of how the
// composite was triggered: whenever the guest state machine is busy it (re)opens
// the readback window; it closes ~1.5s after the composite goes idle. This
// catches partial updates and late/last-surface composites (e.g. rear bumper)
// that the sub_8236D850 hook alone can miss, without leaving readback on during
// racing (flags stay 0 when no vinyl work is queued).
void TickVinylReadbackWindow() {
    if (VinylCompositeBusy() && larecomp::settings::vinyl_auto_readback.Get()) {
        HoldGlobalReadback(ReadbackClient::kVinyl, 1'500'000'000LL);  // +1.5s
    }
}

void Hook_CacheVinylPaint(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r6) {
    g_vinyl_wa.store(static_cast<uint32_t>(r3.u64), std::memory_order_relaxed);
    ArmVinylReadbackWindow();
    static std::atomic_bool logged{false};
    if (!logged.exchange(true)) {
        LARECOMP_APP_INFO("[Vinyl] regen hook fired, wa=0x{:08X} paint=0x{:08X} tex=0x{:08X} player={}",
                          static_cast<uint32_t>(r3.u64), static_cast<uint32_t>(r4.u64),
                          static_cast<uint32_t>(r5.u64), static_cast<uint32_t>(r6.u64));
    }
}
#else // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>
#include <rex/kernel/heap.h>

void Hook_CacheVinylPaint(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r6) {}
#endif // REXGLUE_HAS_XEO3_TARGET
