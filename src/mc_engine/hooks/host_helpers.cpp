// Host versions of the game's two memcpys, memset, row writer and four D3D constant / register writers.
//
// See host_helpers.h for what each function is and what it declines. This file is only the glue: each
// override reads its arguments from the guest registers, asks the native function to do the work, and
// runs the recompiled function (__imp__<name>) when the native one declines or the helper is switched
// off.
//
// What the overrides leave in the registers: r3 and every non-volatile register as the recompiled
// function leaves them (r3 is the destination for memcpy, the device for the others; none of the
// natives touches a register of the context). The volatile registers r4..r12, ctr, cr0, cr6, xer.ca,
// lr and the vector scratch registers keep the caller's values instead of the function's scratch
// values, and the stack below r1 is not written: all dead after a call by the ABI.
//
// The A/B switch is host_helpers_mask (debug only, read at start): bit 0 memcpy, 1 memset, 2 the
// row writer, 3 the shader-constant copy, 4 the constant-bank flush, 5 the C runtime's memcpy, 6 the fetch-constant
// bank flush (rex_sub_82423788), 7 D3DDevice_WriteRegisterBlock, 8 hull test. 0 = all recompiled, 511 = all native (the default);
// 63 = the first six only (the A side of a test of bits 6 and 7).
//
// ring_skip_payload (debug only, read at start, default on): the three ring
// writers (bits 4, 6, 7) then leave the packet words out of the command ring and only advance the ring pointer. It is
// always off unless the no-command-processor driver and the native renderer are running (nothing reads the ring then);
// the Xenia renderer executes the ring and gets every byte whatever the setting says.

#if !defined(REXGLUE_HAS_XEO3_TARGET)
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "host_helpers.h"
#include "vmx_twins.h"
#include "larecomp_log.h"
#include "native_gfx/nocp/nocp_app.h"
#include "settings/larecomp_settings.h"
#if defined(LARECOMP_HAS_GPU)
#include "gpu/gpu.h"
#endif

REX_EXTERN(__imp__rex_sub_8244D5C0);              // memcpy
REX_EXTERN(__imp__rex_sub_823D9890);              // memset
REX_EXTERN(__imp__rex_sub_8218A6E0);              // row writer
REX_EXTERN(__imp__rex_sub_82417678);              // shader constant copy
REX_EXTERN(__imp__D3DDevice_FlushConstantBank);   // constant bank flush
REX_EXTERN(__imp__rex_sub_823DA950);              // the C runtime's memcpy
REX_EXTERN(__imp__rex_sub_82423788);              // fetch-constant bank flush
REX_EXTERN(__imp__rex_sub_821747E8);              // hull test
REX_EXTERN(__imp__D3DDevice_WriteRegisterBlock);  // register block write

namespace {

enum Helper : uint32_t { kMemcpy = 0, kMemset, kRowWrite, kShaderConstF, kFlushBank, kCrtMemcpy, kFlushFetch, kWriteRegBlock, kHullTest, kHelperCount };

const char* const kNames[kHelperCount] = {"memcpy", "memset", "row writer", "shader constant copy", "constant bank flush", "C runtime memcpy", "fetch-constant bank flush", "register block write", "hull test"};

std::atomic<uint32_t> g_declined[kHelperCount];

// The enabled helpers, read once when the first override runs; logs one line.
uint32_t Mask() {
    static const uint32_t mask = [] {
        const uint32_t m = static_cast<uint32_t>(larecomp::settings::host_helpers_mask.Get()) & ((1u << kHelperCount) - 1u);
        LARECOMP_APP_INFO("[HostHelpers] native versions of the game's helpers: mask {:#x} ({})", m,
                          m == 0 ? "all recompiled" : "bits set = native: 1 memcpy, 2 memset, 4 row writer, 8 shader constant copy, 16 constant bank flush, 32 C runtime memcpy, 64 fetch-constant bank flush, 128 register block write, 256 hull test");
        return m;
    }();
    return mask;
}

inline bool On(Helper h) { return (Mask() >> h) & 1u; }

std::atomic<uint64_t> g_skipped_calls{0};
host_helpers::RingSkipLatch g_ring_skip_latch;
std::atomic<bool> g_ring_skip_logged{false};

// Whether the ring writers leave the packet words out (ring_skip_payload and a renderer that never reads the ring). Early calls keep
// writing the packet and leave the decision pending until the native driver and renderer are both ready.
bool RingSkip() {
    bool decided;
    if (g_ring_skip_latch.TryGet(decided)) return decided;

    const std::string driver = larecomp::cvar::GetFlagByName("gpu.driver");
    const bool driver_known = !driver.empty();
    const bool no_cp = mcla::native_gfx::nocp::WantNoCommandProcessor();
#if defined(LARECOMP_HAS_GPU)
    const bool native = mcla::gpu::Enabled();
#else
    const bool native = false;
#endif
    const bool setting = larecomp::settings::ring_skip_payload.Get();
    const bool on = g_ring_skip_latch.Get(setting, driver_known, no_cp, native);
    if (!g_ring_skip_latch.TryGet(decided)) return false;
    if (!g_ring_skip_logged.exchange(true, std::memory_order_relaxed) && (setting || on)) {
        LARECOMP_APP_INFO("[HostHelpers] ring payload skip: {} (ring_skip_payload {}, no-command-processor driver {}, native renderer {})",
                          on ? "ON, the packet words of the ring writers are not written" : "off", setting ? "set" : "not set", no_cp ? "yes" : "no",
                          native ? "yes" : "no");
    }
    return on;
}

// The first, 100th, 10,000th ... skipped call is logged, so an A/B run's log says the switch did something.
void Skipped() {
    const uint64_t n = g_skipped_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == 1 || n == 100 || n == 10000 || n == 1000000 || n == 100000000) {
        LARECOMP_APP_INFO("[HostHelpers] ring payload skip: {} call(s) so far wrote only the ring pointer", n);
    }
}

// A decline is rare (overlap, a window address, a ring wrap): the first few of each kind are logged.
void Declined(Helper h) {
    const uint32_t n = g_declined[h].fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == 1 || n == 100 || n == 10000 || n == 1000000) {
        LARECOMP_APP_INFO("[HostHelpers] {}: {} call(s) so far went to the recompiled code", kNames[h], n);
    }
}

}  // namespace

extern "C" REX_FUNC(rex_sub_8244D5C0) {
    // r3 = dst, r4 = src, r5 = n; returns dst in r3 (which this leaves as it is).
    if (On(kMemcpy) && (ctx.r5.u64 >> 32) == 0) {
        if (host_helpers::Memcpy(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32)) return;
        Declined(kMemcpy);
    }
    __imp__rex_sub_8244D5C0(ctx, base);
}

extern "C" REX_FUNC(rex_sub_823DA950) {
    // The C runtime's memcpy: r3 = dst, r4 = src, r5 = n; returns dst in r3 (left as it is).
    if (On(kCrtMemcpy) && (ctx.r5.u64 >> 32) == 0) {
        if (host_helpers::CrtMemcpy(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32)) return;
        Declined(kCrtMemcpy);
    }
    __imp__rex_sub_823DA950(ctx, base);
}

extern "C" REX_FUNC(rex_sub_823D9890) {
    // r3 = dst, r4 = value, r5 = n; r3 is preserved.
    if (On(kMemset) && (ctx.r5.u64 >> 32) == 0) {
        if (host_helpers::Memset(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32)) return;
        Declined(kMemset);
    }
    __imp__rex_sub_823D9890(ctx, base);
}

extern "C" REX_FUNC(rex_sub_8218A6E0) {
    // r3 object, r4 row table pointer, r5 slot + 1, r6 source, r7 bytes per row, r8 rows.
    if (On(kRowWrite)) {
        if (host_helpers::RowWrite(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32)) return;
        Declined(kRowWrite);
    }
    __imp__rex_sub_8218A6E0(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82417678) {
    // r3 device, r4 first register, r5 source, r6 count of float4, r7 the 64-bit dirty mask.
    if (On(kShaderConstF)) {
        if (host_helpers::ShaderConstF(base, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u64)) return;
        Declined(kShaderConstF);
    }
    __imp__rex_sub_82417678(ctx, base);
}

extern "C" REX_FUNC(D3DDevice_FlushConstantBank) {
    // r3 device, r4 the 64-bit dirty mask, r5 first register, r6 bank base.
    if (On(kFlushBank)) {
        const bool skip = RingSkip();
        if (host_helpers::FlushBank(base, ctx.r3.u32, ctx.r4.u64, ctx.r5.u32, ctx.r6.u32, skip)) {
            if (skip) Skipped();
            return;
        }
        Declined(kFlushBank);
    }
    __imp__D3DDevice_FlushConstantBank(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82423788) {
    // r3 device, r4 the 64-bit dirty mask of the fetch-constant banks.
    if (On(kFlushFetch)) {
        const bool skip = RingSkip();
        if (host_helpers::FlushFetchBank(base, ctx.r3.u32, ctx.r4.u64, skip)) {
            if (skip) Skipped();
            return;
        }
        Declined(kFlushFetch);
    }
    __imp__rex_sub_82423788(ctx, base);
}

extern "C" REX_FUNC(D3DDevice_WriteRegisterBlock) {
    // r3 device, r4 the 64-bit mask, r5 the first register, r6 the source words.
    if (On(kWriteRegBlock)) {
        const bool skip = RingSkip();
        if (host_helpers::WriteRegBlock(base, ctx.r3.u32, ctx.r4.u64, ctx.r5.u32, ctx.r6.u32, skip)) {
            if (skip) Skipped();
            return;
        }
        Declined(kWriteRegBlock);
    }
    __imp__D3DDevice_WriteRegisterBlock(ctx, base);
}
extern "C" REX_FUNC(rex_sub_821747E8) {
    // The culling's hull test: r3 index list, r4 count, r5 vector table, r6 hull set, r8 flag; returns 0 or 255 in r3. Reads guest memory only,
    // so a read outside plain RAM simply sends the call to the recompiled function.
    if (On(kHullTest)) {
        vmx_twins::Mem mem{base};
        const uint32_t r = vmx_twins::HullTest(mem, ctx.r3.u32, ctx.r4.s32, ctx.r5.u32, ctx.r6.u32, ctx.r8.u32, [&ctx] { ctx.fpscr.SetFlushMode(ctx.vscr.nj); });
        if (!mem.bad) {
            ctx.r3.s64 = r;
            return;
        }
        Declined(kHullTest);
    }
    __imp__rex_sub_821747E8(ctx, base);
}
#endif  // !REXGLUE_HAS_XEO3_TARGET
