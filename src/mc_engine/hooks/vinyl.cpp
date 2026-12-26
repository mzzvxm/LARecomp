// Car vinyls: the bumper layer caps, the GPU readback window the decal texture
// needs outside the Vinyl Editor, and .vgp files in the garage's own vinyl screens:
// rows in "Select Vinyl Package" and an export row in "Save Preset".

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "settings/larecomp_settings.h"
#include "mc_engine/decals/decals.h"
#include "mc_engine/decals/decal_format.h"
#include <map>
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
#include <format>
#include <iterator>
#include <string>
#include <vector>

#include "hooks.h"
#include "hooks_internal.h"
#include "larecomp_log.h"
#include "../menus/menu_items.h"
#include "owned_cars.h"  // ShowroomGrowMenuElements
#include "vehicle_rename_ui.h"
#include "../online/online_common.h"  // shared guest-memory helpers (IsGuestPtr, ...)
#include "larecomp_guest.h"
#include "vinyl_finalize_guard.h"
#include "vinyl_trace.h"
#include "vinyl_work.h"
#include <rex/xenos/fetch.h>
#include <rex/xenos/texture.h>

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

REX_EXTERN(__imp__rex_sub_82390940);  // car config import
REX_EXTERN(__imp__rex_sub_82393FE0);  // decode one layer

static bool ReadExtraLayer(uint32_t block, uint32_t input, uint32_t scratch) {
    return larecomp::guest::Call<uint32_t>(__imp__rex_sub_82393FE0, block, input, scratch, 0u) != 0;
}

#include "vinyl_import.inc"

// The car name follows the vinyls in the stream. Report losses once the
// enclosing import has read it, keeping concurrent imports independent.
extern "C" REX_FUNC(rex_sub_82390940) {
    const uint32_t car = ctx.r3.u32;
    const uint32_t previous = g_droppedBumperLayers;
    g_droppedBumperLayers = 0;
    __imp__rex_sub_82390940(ctx, base);
    if (ctx.r3.u8 && g_droppedBumperLayers) {
        const auto* name = reinterpret_cast<const char*>(base + car + 8109);
        LARECOMP_APP_WARN("[Vinyl] {}: dropped {} bumper layers above the 16 per bumper limit.",
                          std::string(name, std::find(name, name + 32, '\0')), g_droppedBumperLayers);
    }
    g_droppedBumperLayers = previous;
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
REX_EXTERN(__imp__rex_sub_822A3998);  // (players, index): the local player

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
static bool TraceOn() {
    const bool on = larecomp::settings::vinyl_trace.Get();
    larecomp::vinyl_trace::SetEnabled(on);
    return on;
}

static uint32_t TraceU32(uint32_t addr, uint32_t fallback = 0) {
    auto* mem = larecomp::guest::AddressSpace();
    if (!mem || !addr) return fallback;
    const uint8_t* p = mem->TranslateVirtual<const uint8_t*>(addr);
    if (!p) return fallback;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

static uint8_t TraceU8(uint32_t addr) {
    auto* mem = larecomp::guest::AddressSpace();
    if (!mem || !addr) return 0;
    const uint8_t* p = mem->TranslateVirtual<const uint8_t*>(addr);
    return p ? p[0] : 0;
}

static std::string TraceCarName(uint32_t paint) {
    if (!paint) return "?";
    const uint32_t p76 = TraceU32(paint + 76);
    if (p76 < 0x10000u || p76 >= 0xFFFF0000u) return "?";
    auto* mem = larecomp::guest::AddressSpace();
    const char* s = mem ? mem->TranslateVirtual<const char*>(p76 + 8) : nullptr;
    if (!s) return "?";
    std::string name;
    for (int i = 0; i < 48 && s[i]; ++i) name += s[i];
    return name;
}

static uint32_t TraceToPhysical(uint32_t address) {
    return (address & 0x1FFFFFFFu) + (((address >> 20) + 0x200u) & 0x1000u);
}

// The fetch constant of a texture resource (or a wrapper whose +0x1C points at
// one), decoded the same way the renderer's ReadTextureFetch does.
static bool TraceTextureKey(uint32_t obj, larecomp::vinyl_trace::Key& out, std::string* raw) {
    auto in_guest = [](uint32_t at) { return at >= 0x80000000u && at <= 0xFFFFFFE0u; };
    if (!in_guest(obj)) return false;
    auto* mem = larecomp::guest::AddressSpace();
    if (!mem) return false;
    auto parse = [&](uint32_t at) -> bool {
        if (!in_guest(at)) return false;
        const uint8_t* h = mem->TranslateVirtual<const uint8_t*>(at + 28);
        if (!h) return false;
        uint32_t dw[6];
        for (int i = 0; i < 6; ++i) {
            dw[i] = (uint32_t(h[4 * i]) << 24) | (uint32_t(h[4 * i + 1]) << 16) |
                    (uint32_t(h[4 * i + 2]) << 8) | h[4 * i + 3];
        }
        if (raw) {
            raw->clear();
            for (int i = 0; i < 6; ++i) *raw += (i ? " " : "") + std::to_string(dw[i]);
        }
        rex::xenos::TextureFetch f{};
        std::memcpy(&f, dw, sizeof(f));
        if (f.type != rex::xenos::FetchConstantType::kTexture) return false;
        if (f.base_address)
            f.base_address = TraceToPhysical(uint32_t(f.base_address) << 12) >> 12;
        if (f.mip_address) f.mip_address = TraceToPhysical(uint32_t(f.mip_address) << 12) >> 12;
        uint32_t wm1 = 0, hm1 = 0, dm1 = 0, minl = 0, maxl = 0;
        rex::xenos::GetSubresourcesFromFetchConstant(f, &wm1, &hm1, &dm1, &out.base_page,
                                                     &out.mip_page, &minl, &maxl);
        out.width = uint16_t(wm1 + 1);
        out.height = uint16_t(hm1 + 1);
        out.mip_max_level = uint8_t(maxl);
        out.format = uint8_t(f.format);
        out.dimension = uint8_t(f.dimension);
        out.tiled = uint8_t(f.tiled);
        out.endian = uint8_t(f.endianness);
        out.packed_mips = uint8_t(f.packed_mips);
        return out.valid();
    };
    if (parse(obj)) return true;
    const uint32_t a = TraceU32(obj + 0x1C);
    const uint32_t b = TraceU32(obj + 0x20);
    return (in_guest(a) && parse(a)) || (in_guest(b) && parse(b));
}

namespace larecomp::vinyl_trace {
bool ParseResourceKey(uint32_t obj, Key& out) {
    return TraceTextureKey(obj, out, nullptr);
}
}  // namespace larecomp::vinyl_trace

static void TraceRegisterTexture(uint32_t obj) {
    if (!larecomp::vinyl_trace::Enabled()) return;
    larecomp::vinyl_trace::Key key;
    if (TraceTextureKey(obj, key, nullptr)) larecomp::vinyl_trace::Register(key);
}

static void TraceWorkState(uint32_t wa, const char* why) {
    if (!larecomp::vinyl_trace::Enabled() || wa < 0x10000u) return;
    const uint32_t car = TraceU32(0x8288DCF8u);
    const bool car_ok = car >= 0x10000u && car < 0xFFFF0000u;
    LARECOMP_APP_INFO(
        "[vinyl] f={} t={} state({}) wa={:#010x} wa.paint={:#010x} wa.tex={:#010x} busy={} "
        "comp={} tear={} partial={} p249={} surf={} idx={} slotTex={:#010x} slotFlag={} "
        "rt=({:#010x},{:#010x},{:#010x}) pairs=({:#010x},{:#010x},{:#010x},{:#010x}) "
        "car={:#010x} car.paint={:#010x} car.tex={:#010x} "
        "flags=({},{},{},{},{},{},{},{})",
        larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
        larecomp::vinyl_trace::NowMs(), why, wa, TraceU32(wa + 244), TraceU32(wa + 256),
        TraceU8(wa + 248), TraceU8(wa + 1696), TraceU8(wa + 252), TraceU8(wa + 254),
        TraceU8(wa + 249), int32_t(TraceU32(wa + 220)), int32_t(TraceU32(wa + 224)),
        TraceU32(wa + 8), TraceU8(wa + 12), TraceU32(wa + 340), TraceU32(wa + 344),
        TraceU32(wa + 348), TraceU32(wa + 0), TraceU32(wa + 4), TraceU32(wa + 8),
        TraceU32(wa + 16), car, car_ok ? TraceU32(car + 20) : 0, car_ok ? TraceU32(car + 1016) : 0,
        car_ok ? TraceU8(car + 604) : 0, car_ok ? TraceU8(car + 605) : 0,
        car_ok ? TraceU8(car + 606) : 0, car_ok ? TraceU8(car + 607) : 0,
        car_ok ? TraceU8(car + 608) : 0, car_ok ? TraceU8(car + 6486) : 0,
        car_ok ? TraceU8(car + 611) : 0, car_ok ? TraceU8(car + 612) : 0);
}

static void TickVinylTrace(uint32_t wa) {
    larecomp::vinyl_trace::g_guest_frame.fetch_add(1, std::memory_order_relaxed);
    if (larecomp::vinyl_trace::Enabled()) {
        static uint32_t last_tick = 0;
        static bool have_tick = false;
        const uint32_t tick = TraceU32(0x827D752Cu);
        if (have_tick && tick < last_tick) {
            const uint32_t loop = TraceU32(0x828CCFC4u);
            const uint32_t pause = TraceU32(0x828CCEA0u);
            const bool valid_loop = loop >= 0x10000u && loop < 0xFFFF0000u;
            const bool valid_pause = pause >= 0x10000u && pause < 0xFFFF0000u;
            LARECOMP_APP_INFO(
                "[vinyl] f={} t={} clock-back from={} to={} loop76={:#04x} pause4={} pause10={}",
                larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                larecomp::vinyl_trace::NowMs(), last_tick, tick,
                valid_loop ? TraceU8(loop + 76) : 0,
                valid_pause ? TraceU8(pause + 4) : 0,
                valid_pause ? TraceU8(pause + 10) : 0);
        }
        last_tick = tick;
        have_tick = true;
    }
    if (!larecomp::vinyl_trace::Enabled() || !wa) return;
    static uint32_t slot_seen = 0;
    const uint32_t slot = TraceU32(wa + 8);
    if (slot && slot != slot_seen) {
        slot_seen = slot;
        for (uint32_t off = 0; off < 64; off += 4) {
            const uint32_t p = TraceU32(slot + off);
            if (p < 0x10000u || p >= 0xFFFF0000u) continue;
            larecomp::vinyl_trace::Key key;
            if (TraceTextureKey(p, key, nullptr)) {
                larecomp::vinyl_trace::Register(key);
                LARECOMP_APP_INFO(
                    "[vinyl] f={} t={} slot(wa+8)={:#010x} +{:#x} -> {:#010x} key={}x{} fmt{} "
                    "base{:08x} mip{:08x} L0-{} tiled={} end={} pack={}",
                    larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                    larecomp::vinyl_trace::NowMs(), slot, off, p, key.width, key.height,
                    key.format, key.base_page << 12, key.mip_page << 12, key.mip_max_level,
                    key.tiled, key.endian, key.packed_mips);
            }
        }
    }
    static uint32_t ptr_seen[6] = {};
    static larecomp::vinyl_trace::Key key_seen[6] = {};
    static bool key_valid_seen[6] = {};
    const uint32_t key_fields[6] = {wa + 0, wa + 4, wa + 8, wa + 16, wa + 20, wa + 256};
    for (int i = 0; i < 6; ++i) {
        const uint32_t ptr = TraceU32(key_fields[i]);
        larecomp::vinyl_trace::Key key;
        const bool valid = ptr && TraceTextureKey(ptr, key, nullptr);
        if (!ptr) {
            ptr_seen[i] = 0;
            key_valid_seen[i] = false;
            continue;
        }
        if (ptr == ptr_seen[i] && valid == key_valid_seen[i] &&
            (!valid || key == key_seen[i]))
            continue;
        const bool same_ptr = ptr == ptr_seen[i];
        ptr_seen[i] = ptr;
        key_valid_seen[i] = valid;
        if (!valid) continue;
        key_seen[i] = key;
        larecomp::vinyl_trace::Register(key);
        LARECOMP_APP_INFO(
            "[vinyl] f={} t={} field(wa+{})={:#010x} key={}x{} fmt{} base{:08x} mip{:08x} L0-{} tiled={} end={} pack={} rekey={}",
            larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
            larecomp::vinyl_trace::NowMs(), key_fields[i] - wa, ptr, key.width,
            key.height, key.format, key.base_page << 12, key.mip_page << 12,
            key.mip_max_level, key.tiled, key.endian, key.packed_mips, same_ptr);
    }
    static uint32_t last[24] = {};
    uint32_t now[24] = {TraceU32(wa + 244), TraceU32(wa + 256), TraceU8(wa + 248),
                        TraceU8(wa + 1696), TraceU8(wa + 252), TraceU8(wa + 254),
                        TraceU8(wa + 249), TraceU32(wa + 220), TraceU32(wa + 224),
                        TraceU32(0x8288DCF8u + 604), TraceU32(0x8288DCF8u + 1016),
                        TraceU32(wa + 12), TraceU32(wa + 340), TraceU32(wa + 344),
                        TraceU32(wa + 348), TraceU32(wa + 352), TraceU32(wa + 0),
                        TraceU32(wa + 4), TraceU32(wa + 8), TraceU32(wa + 16)};
    if (std::memcmp(last, now, sizeof(now)) != 0) {
        std::memcpy(last, now, sizeof(now));
        TraceWorkState(wa, "tick");
    }
}

void TickVinylReadbackWindow() {
    if (larecomp::settings::vinyl_delivery_probe.Get()) {
        static int probe_ticks = 0;
        static bool probe_done = false;
        if (!probe_done && ++probe_ticks > 300 && (probe_ticks % 30) == 0) {
            auto* rt = REX_RUNTIME();
            PPCFunc* get_mission = rt ? rt->FindFunction(0x826C5850).value_or(nullptr) : nullptr;
            if (get_mission) {
                const uint32_t delivery = larecomp::guest::Call<uint32_t>(get_mission, 0x820BC628u);
                const uint32_t delivery_sc = larecomp::guest::Call<uint32_t>(get_mission, 0x820BC5DCu);
                auto state_of = [](uint32_t obj) {
                    const uint32_t st = TraceU32(obj + 656);
                    return st ? int32_t(TraceU32(st + 4)) : -1;
                };
                if (delivery && state_of(delivery) != 5) {
                    PPCFunc* set_state = rt->FindFunction(0x826C6FC0).value_or(nullptr);
                    if (set_state) {
                        const uint32_t rc = larecomp::guest::Call<uint32_t>(set_state, delivery, 5u, 0u);
                        LARECOMP_APP_INFO("[vinyl] mission-probe t={} started DELIVERY -> {:#010x}, state now {}",
                                          probe_ticks, rc, state_of(delivery));
                    }
                }
                if (delivery || delivery_sc) probe_done = true;
            }
        }
    }
    static uint32_t last_wa = 0;
    TraceOn();
    uint32_t wa = g_vinyl_wa.load(std::memory_order_relaxed);
    if (!wa) wa = last_wa;
    last_wa = wa;
    TickVinylTrace(wa);
    if (VinylCompositeBusy() && larecomp::settings::vinyl_auto_readback.Get()) {
        HoldGlobalReadback(ReadbackClient::kVinyl, 1'500'000'000LL);  // +1.5s
    }
}

void Hook_CacheVinylPaint(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r6) {
    g_vinyl_wa.store(static_cast<uint32_t>(r3.u64), std::memory_order_relaxed);
    ArmVinylReadbackWindow();
    if (larecomp::settings::vinyl_force_finalize_stall.Get()) {
        uint8_t* mem = larecomp::guest::Membase();
        const uint32_t player =
            mem ? larecomp::guest::Call<uint32_t>(__imp__rex_sub_822A3998,
                                                  ReadGuestU32(mem, 0x82874374u), 0)
                : 0;
        const uint32_t player_key = player ? ReadGuestU32(mem, player + 1016) : 0;
        const uint32_t vehicle = player ? ReadGuestU32(mem, player + 48) : 0;
        const uint32_t car_model = mem ? ReadGuestU32(mem, 0x8288DCF8u) : 0;
        const uint32_t model_key =
            mem && car_model >= 0x10000u ? ReadGuestU32(mem, car_model + 1016) : 0;
        if (TraceOn()) {
            static int probes = 0;
            if (probes < 12) {
                ++probes;
                LARECOMP_APP_INFO(
                    "[vinyl] f={} t={} force-probe r6={:#010x} player={:#010x} key={:#010x} "
                    "model={:#010x} model_key={:#010x} vehicle={:#010x}",
                    larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                    larecomp::vinyl_trace::NowMs(), static_cast<uint32_t>(r6.u64), player,
                    player_key, car_model, model_key, vehicle);
            }
        }
        const uint32_t who = static_cast<uint32_t>(r6.u64);
        if (mem && vehicle && (who == player_key || who == model_key)) {
            static uint32_t first_vehicle = 0;
            if (!first_vehicle) {
                first_vehicle = vehicle;
                if (TraceOn()) {
                    LARECOMP_APP_INFO(
                        "[vinyl] f={} t={} force-first-vehicle vehicle={:#010x} player={:#010x} r6={:#010x}",
                        larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                        larecomp::vinyl_trace::NowMs(), vehicle, player,
                        static_cast<uint32_t>(r6.u64));
                }
            } else if (vehicle != first_vehicle) {
                larecomp::vinyl_trace::g_forced_regen_wa.store(static_cast<uint32_t>(r3.u64),
                                                               std::memory_order_relaxed);
                larecomp::vinyl_trace::g_forced_regen_paint.store(static_cast<uint32_t>(r4.u64),
                                                                  std::memory_order_relaxed);
                larecomp::vinyl_trace::g_forced_regen_reset_done.store(false,
                                                                      std::memory_order_relaxed);
                if (TraceOn()) {
                    LARECOMP_APP_INFO(
                        "[vinyl] f={} t={} forced-regen-arm wa={:#010x} paint={:#010x} vehicle={:#010x}",
                        larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                        larecomp::vinyl_trace::NowMs(), static_cast<uint32_t>(r3.u64),
                        static_cast<uint32_t>(r4.u64), vehicle);
                }
            }
        }
    }
    if (TraceOn()) {
        larecomp::vinyl_trace::Key key;
        std::string raw;
        const bool have_key = TraceTextureKey(static_cast<uint32_t>(r5.u64), key, &raw);
        if (have_key) larecomp::vinyl_trace::Register(key);
        LARECOMP_APP_INFO(
            "[vinyl] f={} t={} regen-start wa={:#010x} paint={:#010x} tex={:#010x} player={} "
            "car='{}' tex_key={} dwords=[{}] wa.paint={:#010x} wa.tex={:#010x} busy={} comp={}",
            larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
            larecomp::vinyl_trace::NowMs(), static_cast<uint32_t>(r3.u64),
            static_cast<uint32_t>(r4.u64), static_cast<uint32_t>(r5.u64),
            static_cast<uint32_t>(r6.u64),
            TraceCarName(static_cast<uint32_t>(r4.u64)),
            have_key ? std::format("{}x{} fmt{} base{:08x} mip{:08x} L0-{} depth{} tiled={} end={} pack={}",
                                   key.width, key.height, key.format, key.base_page << 12,
                                   key.mip_page << 12, key.mip_max_level, key.dimension,
                                   key.tiled, key.endian, key.packed_mips)
                     : std::string("?"),
            raw, TraceU32(static_cast<uint32_t>(r3.u64) + 244),
            TraceU32(static_cast<uint32_t>(r3.u64) + 256),
            TraceU8(static_cast<uint32_t>(r3.u64) + 248),
            TraceU8(static_cast<uint32_t>(r3.u64) + 1696));
    }
    static std::atomic_bool logged{false};
    if (!logged.exchange(true)) {
        LARECOMP_APP_INFO("[Vinyl] regen hook fired, wa=0x{:08X} paint=0x{:08X} tex=0x{:08X} player={}",
                          static_cast<uint32_t>(r3.u64), static_cast<uint32_t>(r4.u64),
                          static_cast<uint32_t>(r5.u64), static_cast<uint32_t>(r6.u64));
    }
}

REX_EXTERN(__imp__rex_sub_8236D2A0);  // partial-update setup
REX_EXTERN(__imp__rex_sub_8236D8A0);  // work-area teardown request
REX_EXTERN(__imp__rex_sub_8236EF30);  // end of full regen: async job start
REX_EXTERN(__imp__rex_sub_8236DAE0);  // async job done
REX_EXTERN(__imp__rex_sub_8236D158);  // livery texture slot allocate
REX_EXTERN(__imp__rex_sub_8236D1B8);  // livery texture slot release
REX_EXTERN(__imp__rex_sub_8236FCE8);  // partial-update frame driver
REX_EXTERN(__imp__rex_sub_821BD8C0);  // clock reset: zeroes +44 and +48

REX_EXTERN(__imp__rex_sub_8236D850);  // start full regeneration
extern "C" REX_FUNC(rex_sub_8236D850) {
    const std::lock_guard lock(larecomp::vinyl::work_area_mutex);
    __imp__rex_sub_8236D850(ctx, base);
}

extern "C" REX_FUNC(rex_sub_8236D2A0) {
    const std::lock_guard lock(larecomp::vinyl::work_area_mutex);
    const uint32_t wa = ctx.r3.u32;
    if (TraceOn()) {
        TraceRegisterTexture(static_cast<uint32_t>(ctx.r5.u64));
        LARECOMP_APP_INFO(
            "[vinyl] f={} t={} partial-start wa={:#010x} paint={:#010x} tex={:#010x} a={} b={} c={} "
            "car='{}'",
            larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
            larecomp::vinyl_trace::NowMs(), wa, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32,
            ctx.r7.u32, ctx.r8.u32, TraceCarName(ctx.r4.u32));
    }
    __imp__rex_sub_8236D2A0(ctx, base);
    if (larecomp::vinyl_trace::Enabled()) TraceWorkState(wa, "partial-setup");
}

extern "C" REX_FUNC(rex_sub_8236D8A0) {
    // Both frame drivers consume the teardown flag at entry. A driver
    // already past that check must finish before the car can be freed.
    const std::lock_guard lock(larecomp::vinyl::work_area_mutex);
    if (larecomp::vinyl_trace::Enabled()) {
        LARECOMP_APP_INFO("[vinyl] f={} t={} teardown-request wa={:#010x} paint={:#010x} wa.paint={:#010x}",
                          larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                          larecomp::vinyl_trace::NowMs(), ctx.r3.u32, ctx.r4.u32,
                          TraceU32(ctx.r3.u32 + 244));
    }
    __imp__rex_sub_8236D8A0(ctx, base);
}

extern "C" REX_FUNC(rex_sub_8236EF30) {
    const uint32_t wa = ctx.r3.u32;
    const bool trace = larecomp::vinyl_trace::Enabled();
    if (trace) {
        TraceWorkState(wa, "regen-end");
    }
    __imp__rex_sub_8236EF30(ctx, base);
    const bool valid_wa = wa >= 0x10000u && wa < 0xFFFF0000u;
    if (ctx.r3.u32 == 0 && valid_wa &&
        larecomp::settings::vinyl_force_finalize_stall.Get() &&
        larecomp::vinyl_trace::g_forced_regen_wa.load(std::memory_order_relaxed) == wa &&
        larecomp::vinyl_trace::g_forced_regen_paint.load(std::memory_order_relaxed) ==
            ReadGuestU32(base, wa + 244) &&
        !larecomp::vinyl_trace::g_forced_regen_reset_done.load(std::memory_order_relaxed)) {
        const uint32_t old_tick = ReadGuestU32(base, 0x827D752Cu);
        const uint32_t old_target = ReadGuestU32(base, wa + 1712);
        WriteGuestU32(base, 0x827D752Cu, 0);
        WriteGuestU32(base, 0x827D7530u, 0);
        larecomp::vinyl_trace::g_forced_regen_reset_done.store(true, std::memory_order_relaxed);
        if (trace) {
            LARECOMP_APP_INFO(
                "[vinyl] f={} t={} force-reset wa={:#010x} tick={} -> 0 target={}",
                larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                larecomp::vinyl_trace::NowMs(), wa, old_tick, old_target);
        }
    }
    if (ctx.r3.u32 == 0 && valid_wa && larecomp::settings::vinyl_finalize_guard.Get()) {
        const uint32_t tick = ReadGuestU32(base, 0x827D752Cu);
        const uint32_t target = ReadGuestU32(base, wa + 1712);
        const bool async_busy = base[wa + 1696] != 0;
        const auto step = mc::vinyl_finalize::Step(tick, target, async_busy, true);
        if (step.restamp) {
            WriteGuestU32(base, wa + 1712, step.target);
            if (trace) {
                LARECOMP_APP_INFO(
                    "[vinyl] f={} t={} finalize-restamp wa={:#010x} tick={} target={} -> {}",
                    larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                    larecomp::vinyl_trace::NowMs(), wa, tick, target, step.target);
            }
        }
    }
    if (ctx.r3.u32 != 0 && valid_wa &&
        larecomp::vinyl_trace::g_forced_regen_wa.load(std::memory_order_relaxed) == wa &&
        larecomp::vinyl_trace::g_forced_regen_paint.load(std::memory_order_relaxed) ==
            ReadGuestU32(base, wa + 244)) {
        larecomp::vinyl_trace::g_forced_regen_wa.store(0, std::memory_order_relaxed);
        larecomp::vinyl_trace::g_forced_regen_paint.store(0, std::memory_order_relaxed);
        larecomp::vinyl_trace::g_forced_regen_reset_done.store(false, std::memory_order_relaxed);
    }
    if (trace) {
        const uint32_t now_tick = TraceU32(0x827D752Cu);
        const uint32_t last_tick = TraceU32(wa + 1712);
        const int32_t diff = int32_t(now_tick) - int32_t(last_tick);
        LARECOMP_APP_INFO(
            "[vinyl] f={} t={} regen-end-ret ret={} wa={:#010x} comp={} job={} tick={} target={} diff={}",
            larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
            larecomp::vinyl_trace::NowMs(), ctx.r3.u32, wa, TraceU8(wa + 1696),
            int32_t(TraceU32(wa + 1700)), now_tick, last_tick, diff);
        static int timer_logs = 0;
        const bool report = ctx.r3.u32 != 0 || timer_logs < 3 || diff < 0 || diff > 7 ||
                            (timer_logs % 150) == 0;
        if (report) {
            ++timer_logs;
            LARECOMP_APP_INFO(
                "[vinyl] f={} t={} regen-timer wa={:#010x} tick={} target={} diff={} ret={}",
                larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                larecomp::vinyl_trace::NowMs(), wa, now_tick, last_tick, diff, ctx.r3.u32);
        } else {
            ++timer_logs;
        }
    }
}

extern "C" REX_FUNC(rex_sub_821BD8C0) {
    const uint32_t obj = ctx.r3.u32;
    const uint32_t lr = ctx.lr;
    const bool trace = larecomp::vinyl_trace::Enabled();
    const uint32_t before = trace ? TraceU32(0x827D752Cu) : 0;
    __imp__rex_sub_821BD8C0(ctx, base);
    if (trace) {
        LARECOMP_APP_INFO(
            "[vinyl] f={} t={} clock-reset obj={:#010x} lr={:#010x} tick_before={} tick_after={}",
            larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
            larecomp::vinyl_trace::NowMs(), obj, lr, before, TraceU32(0x827D752Cu));
    }
}

extern "C" REX_FUNC(rex_sub_8236DAE0) {
    const uint32_t wa = ctx.r3.u32;
    if (larecomp::vinyl_trace::Enabled()) {
        LARECOMP_APP_INFO("[vinyl] f={} t={} job-done-enter wa={:#010x} comp={} job={}",
                          larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                          larecomp::vinyl_trace::NowMs(), wa, TraceU8(wa + 1696),
                          int32_t(TraceU32(wa + 1700)));
    }
    __imp__rex_sub_8236DAE0(ctx, base);
    if (larecomp::vinyl_trace::Enabled()) {
        LARECOMP_APP_INFO("[vinyl] f={} t={} job-done wa={:#010x} comp={} job={}",
                          larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                          larecomp::vinyl_trace::NowMs(), wa, TraceU8(wa + 1696),
                          int32_t(TraceU32(wa + 1700)));
    }
}

extern "C" REX_FUNC(rex_sub_8236D158) {
    const uint32_t wa = ctx.r3.u32;
    const uint32_t arg = ctx.r4.u32;
    __imp__rex_sub_8236D158(ctx, base);
    if (larecomp::vinyl_trace::Enabled()) {
        LARECOMP_APP_INFO("[vinyl] f={} t={} tex-slot-alloc wa={:#010x} arg={} -> tex={:#010x}",
                          larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                          larecomp::vinyl_trace::NowMs(), wa, arg, ctx.r3.u32);
    }
}

extern "C" REX_FUNC(rex_sub_8236D1B8) {
    const uint32_t wa = ctx.r3.u32;
    const uint32_t tex = ctx.r4.u32;
    if (larecomp::vinyl_trace::Enabled()) {
        LARECOMP_APP_INFO("[vinyl] f={} t={} tex-slot-free wa={:#010x} tex={:#010x}",
                          larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                          larecomp::vinyl_trace::NowMs(), wa, tex);
    }
    __imp__rex_sub_8236D1B8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_8236FCE8) {
    const std::lock_guard lock(larecomp::vinyl::work_area_mutex);
    const bool trace = larecomp::vinyl_trace::Enabled();
    const uint32_t wa = ctx.r3.u32;
    static uint32_t last[8] = {};
    if (trace && wa >= 0x10000u && TraceU8(wa + 254)) {
        const uint32_t now[8] = {TraceU8(wa + 254), TraceU8(wa + 249), TraceU32(wa + 60),
                                 TraceU32(wa + 64), TraceU32(wa + 220), TraceU32(wa + 224),
                                 TraceU32(wa + 244), TraceU32(wa + 256)};
        if (std::memcmp(last, now, sizeof(now)) != 0) {
            std::memcpy(last, now, sizeof(now));
            LARECOMP_APP_INFO(
                "[vinyl] f={} t={} partial-frame wa={:#010x} surfSel={} idxSel={} curSurf={} "
                "curIdx={} paint={:#010x} tex={:#010x}",
                larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                larecomp::vinyl_trace::NowMs(), wa, int32_t(now[2]), int32_t(now[3]),
                int32_t(now[4]), int32_t(now[5]), now[6], now[7]);
        }
    }
    __imp__rex_sub_8236FCE8(ctx, base);
}

namespace {

constexpr uint32_t kVgpMagic = 0x47565852;  // "RXVG"
constexpr uint32_t kVgpVersion = 1;
constexpr uint32_t kVinylSurfaces = 5;
constexpr uint32_t kLayerStride = 20;
constexpr uint32_t kCapsTable = 0x820510B0;
constexpr uint32_t kOffsetsTable = 0x827E9770;

// The guest-memory helpers (IsGuestPtr, GuestRead/Write*, GuestCStr) moved to
// online/online_common.cpp so the online translation units can link them too;
// online_common.h (included above) declares them. They keep external linkage.

// Reads the car name C-string at *(paint+76)+8; sanitizes to a filename token.
std::string ReadCarName(rex::kernel::GuestAddressSpace* mem, uint32_t paint) {
    std::string name;
    uint32_t p76 = GuestRead32(mem, paint + 76);
    if (IsGuestPtr(p76)) {
        uint32_t str_addr = p76 + 8;
        const auto* s = mem->TranslateVirtual<const char*>(str_addr);
        for (int i = 0; i < 48 && s[i]; ++i) {
            char c = s[i];
            name += (std::isalnum(static_cast<unsigned char>(c))) ? c : '_';
        }
    }
    return name.empty() ? "car" : name;
}

struct VgpLayer {
    uint32_t idx;
    uint8_t bytes[kLayerStride];
};

struct VgpPackage {
    std::string car;  // the car it was exported from
    std::vector<VgpLayer> layers[kVinylSurfaces];
    std::string name;
    std::vector<uint8_t> decals;  // the pictures of the player-made ones, after the layers
};

uint16_t LayerShape(const uint8_t* layer) { return uint16_t((uint32_t(layer[16]) << 8) | layer[17]); }
bool LayerIsDecal(const uint8_t* layer) {
    return !layer[19] && larecomp::decals::IsOurShape(LayerShape(layer));
}

// Whether a layer names a shape the game has. A file that holds anything else
// (an export taken from memory that was no longer the car's) crashes the regen.
// The library's counts are checked once it is loaded (0x8288DFC4; lib+0 vector
// shapes, lib+12+4*category bitmap shapes, the index being category*1000+local).
bool LayerShapeValid(const uint8_t* layer) {
    const uint32_t shape = (uint32_t(layer[16]) << 8) | layer[17];
    const uint8_t vector = layer[19];
    if (shape == 0xFFFF) return true;  // empty
    if (vector > 1) return false;
    if (!vector && shape / 1000 >= 23) return false;

    auto* mem = larecomp::guest::AddressSpace();
    const uint32_t lib = mem ? GuestRead32(mem, 0x8288DFC4) : 0;
    if (!IsGuestPtr(lib)) return true;
    const uint32_t count = GuestRead32(mem, vector ? lib : lib + 12 + 4 * (shape / 1000));
    return !count || (vector ? shape : shape % 1000) < count;
}

// Reads a .vgp: header ints little-endian, layer bytes as they sit in guest memory.
bool ReadVgp(const std::filesystem::path& file, VgpPackage& out) {
    std::ifstream in(file, std::ios::binary);
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto u8 = file.filename().u8string();
    const std::string shown(u8.begin(), u8.end());
    size_t o = 0;
    auto rd32 = [&](uint32_t& v) -> bool {
        if (o + 4 > buf.size()) return false;
        v = uint32_t(buf[o]) | (uint32_t(buf[o + 1]) << 8) | (uint32_t(buf[o + 2]) << 16) |
            (uint32_t(buf[o + 3]) << 24);
        o += 4;
        return true;
    };

    uint32_t magic = 0, ver = 0, nlen = 0, nsurf = 0;
    if (!rd32(magic) || magic != kVgpMagic) {
        LARECOMP_APP_ERROR("[Vinyl] {} is not a RexGlue .vgp (bad magic).", shown);
        return false;
    }
    rd32(ver);
    if (ver != kVgpVersion)
        LARECOMP_APP_INFO("[Vinyl] {}: file format v{} (reader is v{}); reading anyway.", shown, ver,
                          kVgpVersion);
    if (!rd32(nlen) || nlen > buf.size() - o) {
        LARECOMP_APP_ERROR("[Vinyl] {} is truncated.", shown);
        return false;
    }
    out.car.assign(reinterpret_cast<const char*>(buf.data() + o), nlen);
    o += nlen;
    if (!rd32(nsurf) || nsurf != kVinylSurfaces) {
        LARECOMP_APP_ERROR("[Vinyl] {}: unexpected surface count ({}).", shown, nsurf);
        return false;
    }

    // Per surface: {cap, used, [localIdx u32 + 20 raw bytes]...}. The file's cap is
    // not used; layers are placed by the live caps.
    for (uint32_t s = 0; s < kVinylSurfaces; ++s) {
        uint32_t fcap = 0, used = 0;
        if (!rd32(fcap) || !rd32(used)) {
            LARECOMP_APP_ERROR("[Vinyl] {}: truncated surface {}.", shown, s);
            return false;
        }
        for (uint32_t i = 0; i < used; ++i) {
            VgpLayer layer;
            if (!rd32(layer.idx) || o + kLayerStride > buf.size()) {
                LARECOMP_APP_ERROR("[Vinyl] {}: truncated layer data (surface {}).", shown, s);
                return false;
            }
            std::memcpy(layer.bytes, buf.data() + o, kLayerStride);
            o += kLayerStride;
            if (!LayerIsDecal(layer.bytes) && !LayerShapeValid(layer.bytes)) {
                LARECOMP_APP_ERROR("[Vinyl] {} is damaged (surface {}, layer {}); not used.", shown,
                                   s, layer.idx);
                return false;
            }
            out.layers[s].push_back(layer);
        }
    }
    const auto stem = file.stem().u8string();
    out.name.assign(stem.begin(), stem.end());
    out.decals.assign(buf.begin() + o, buf.end());
    return true;
}

}  // namespace

// ===========================================================================
// .vgp rows in the garage's "Select Vinyl Package" list
// ===========================================================================
//
//   sub_826A6BB0  CreateVinylPresetMenu: enables one Dynamic child of the
//                 Vinyl_Preset_Selection state per package (the game's own, then
//                 the save's three). The XML holds 50 of them, and the game's
//                 packages take most: AmendVinylMenu adds kExtraRows as the
//                 game reads tune/ui/garage/Vinyls.sc.xml at boot
//                 (gameplay/garage_fixes_open.cpp). The garage movie draws 70
//                 rows of a list until its array is grown.
//   sub_826A2520  LoadPresetVinyl: reads the highlighted row's "userdefined"
//                 value (< 0 one of the game's, 0..2 a save slot).
//   sub_8269CA20  applies a save-slot block to the current car and starts the
//                 regen: u8 used, then the 288 layers by absolute slot at +4.
//
// Export is a fourth row of "Save Preset" (AmendVinylMenu), which saves preset
// kExportPreset through the game's sub_8269C960. That one is not a slot of the
// save: the game's routine fills a block of ours with the current car's layers,
// the rename window asks for a name, and the block is written as a .vgp.
//
// The files get the values from kFileRow up. They are read when the list is
// built, so a row that is shown can always be applied: the screen that follows
// waits for the regen and has no way out without one.

REX_EXTERN(__imp__rex_sub_826A6BB0);
REX_EXTERN(__imp__rex_sub_826A2520);
REX_EXTERN(__imp__rex_sub_821FA230);  // mcUIManager::FindElement(name)
REX_EXTERN(__imp__rex_sub_8268DB80);  // state: enable and return the next free Dynamic child
REX_EXTERN(__imp__rex_sub_8268DA78);  // state: (name, create) data value {type, value}
REX_EXTERN(__imp__rex_sub_8263B860);  // state: set the visible text from a string-table key
REX_EXTERN(__imp__rex_sub_8269CA20);  // apply a save-slot vinyl block
REX_EXTERN(__imp__rex_sub_8269C960);  // copy the current car's layers into a save-slot block

namespace {

constexpr uint32_t kPresetListName = 0x820B9E14;  // "Vinyl_Preset_Selection"
constexpr uint32_t kUserDefinedName = 0x820B9878;  // "userdefined"
constexpr uint32_t kGarageRow = 39348;       // highlighted row, -1 = none
constexpr uint32_t kGarageRowState = 39352;  // its state
constexpr uint32_t kGarageLoaded = 57712;    // the game's loader writes 2 when done
constexpr uint32_t kFileRow = 100;
constexpr uint32_t kXmlRows = 50;     // Dynamic children in the game's XML
constexpr uint32_t kExtraRows = 100;  // added by AmendVinylMenu
constexpr uint32_t kListRows = kXmlRows + kExtraRows;
constexpr uint32_t kMovieRows = 70;
constexpr uint32_t kMaxFileRows = kExtraRows;
constexpr uint32_t kRowKeyBytes = 16;
constexpr size_t kRowLabelBytes = 36;
constexpr uint32_t kBlockLayers = 288;
constexpr uint32_t kBlockBytes = 4 + kBlockLayers * kLayerStride;
constexpr uint32_t kGarageVtable = 0x820B93DC;
constexpr uint32_t kGaragePresets = 21856;  // the save's preset blocks
constexpr uint32_t kPresetStride = 5764;
constexpr uint32_t kExportPreset = 3;       // one past the save's three
constexpr uint32_t kPlayers = 0x82874374;
constexpr int kNameWindow = 1;              // our requests to the rename window
constexpr const char* kExportKey = "LAR_VGP_EXPORT";
// The message box AmendVinylMenu adds, and the string-table keys it reads.
constexpr const char* kNoticeState = "LarVinylExport";
constexpr const char* kNoticeTitleKey = "LAR_VGP_NOTICE_TITLE";
constexpr const char* kNoticeTextKey = "LAR_VGP_NOTICE_TEXT";
constexpr uint32_t kUiManagerPtr = 0x8286D804;
constexpr uint32_t kFindStateFn = 0x82691650;  // (hsm, name) -> state
// UI.ActivateAndFocus(state) is three calls on the state (online/car_guard.cpp).
constexpr uint32_t kStateActivate = 108;
constexpr uint32_t kStateFocus = 64;
constexpr uint32_t kStateShow = 96;

// Game thread only.
std::vector<VgpPackage> g_packages;
uint32_t g_row_keys = 0;
uint32_t g_block = 0;

// A row holds one line: a longer text wraps over the row below. An exported file
// (vinyl_<car>_<YYYYMMDD>_<HHMMSS>) is shown as "<car>  <day> <month> <time>";
// any other name as it is, '_' read as a space. Either is cut to fit.
std::string RowLabel(const std::filesystem::path& file) {
    const auto u8 = file.stem().u8string();
    std::string name(u8.begin(), u8.end());

    std::string date;
    constexpr size_t kStampBytes = 16;  // "_YYYYMMDD_HHMMSS"
    if (name.size() > kStampBytes) {
        const std::string stamp = name.substr(name.size() - kStampBytes);
        bool ok = stamp[0] == '_' && stamp[9] == '_';
        for (size_t i = 1; ok && i < kStampBytes; ++i)
            if (i != 9) ok = std::isdigit(static_cast<unsigned char>(stamp[i])) != 0;
        const int month = ok ? (stamp[5] - '0') * 10 + (stamp[6] - '0') : 0;
        if (month >= 1 && month <= 12) {
            static constexpr const char* kMonths[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                                        "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
            date = "  " + stamp.substr(7, 2) + " " + kMonths[month - 1] + " " + stamp.substr(10, 2) +
                   ":" + stamp.substr(12, 2);
            name.resize(name.size() - kStampBytes);
            for (const char* prefix : {"vinyl_", "vp_"})
                if (name.rfind(prefix, 0) == 0) name.erase(0, std::strlen(prefix));
        }
    }

    std::string label;
    for (char c : name) {
        if (c == '<' || c == '>') continue;  // '<' starts a table tag
        if (c == '_') c = ' ';
        if (c == ' ' && (label.empty() || label.back() == ' ')) continue;
        label += c;
    }
    const size_t room = kRowLabelBytes - date.size();
    if (label.size() > room) {
        size_t cut = room - 2;
        while (cut && (static_cast<uint8_t>(label[cut]) & 0xC0) == 0x80) --cut;
        label.resize(cut);
        label += "..";
    }
    while (!label.empty() && label.back() == ' ') label.pop_back();
    return label + date;
}

std::vector<std::filesystem::path> ListVgpFiles() {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::current_path(ec) / "vinyls";
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".vgp") files.push_back(it->path());
    // Oldest first: what was just exported or dropped in is the last row, one
    // step up from the top of the list.
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> dated;
    for (auto& file : files) {
        std::error_code time_ec;
        dated.emplace_back(std::filesystem::last_write_time(file, time_ec), std::move(file));
    }
    std::sort(dated.begin(), dated.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : a.second < b.second;
    });
    files.clear();
    for (auto& entry : dated) files.push_back(std::move(entry.second));
    return files;
}

void AppendVgpRows(PPCContext& ctx, uint8_t* base) {
    using larecomp::guest::Call;
    g_packages.clear();
    const uint32_t list = Call<uint32_t>(__imp__rex_sub_821FA230, kPresetListName);
    if (!list) return;
    if (!g_row_keys) {
        auto* memory = larecomp::guest::AddressSpace();
        g_row_keys = memory ? memory->SystemHeapAlloc(kRowKeyBytes * kMaxFileRows, 16) : 0;
        if (!g_row_keys) return;
    }

    const auto files = ListVgpFiles();
    if (!files.empty()) {
        static_assert(kListRows > kMovieRows);
        const auto r3 = ctx.r3.u64;
        const int32_t elements = ShowroomGrowMenuElements(ctx, base, "GARAGEMOVIE", kListRows);
        ctx.r3.u64 = r3;
        if (elements < int32_t(kListRows))
            LARECOMP_APP_ERROR("[Vinyl] Package list: the movie holds {} rows of {}.", elements,
                               kListRows);
    }
    size_t left_out = 0;
    for (const auto& file : files) {
        VgpPackage package;
        if (!ReadVgp(file, package)) continue;
        const uint32_t row = uint32_t(g_packages.size());
        const uint32_t state =
            row < kMaxFileRows ? Call<uint32_t>(__imp__rex_sub_8268DB80, list) : 0;
        if (!state) {
            ++left_out;
            continue;
        }

        char key[kRowKeyBytes] = {};
        std::snprintf(key, sizeof(key), "LAR_VGP_%03u", row);
        std::memcpy(base + g_row_keys + kRowKeyBytes * row, key, sizeof(key));
        mcla_menu::SetGameText(key, RowLabel(file).c_str());
        Call<void>(__imp__rex_sub_8263B860, state, g_row_keys + kRowKeyBytes * row);

        const uint32_t value =
            Call<uint32_t>(__imp__rex_sub_8268DA78, state, kUserDefinedName, 0);
        if (value) {
            WriteGuestU32(base, value + 0, 1);  // integer
            WriteGuestU32(base, value + 4, kFileRow + row);
        }
        g_packages.push_back(std::move(package));
    }
    LARECOMP_APP_INFO("[Vinyl] Package list: {} of {} .vgp file(s) shown.", g_packages.size(),
                      files.size());
    if (left_out)
        LARECOMP_APP_INFO("[Vinyl] Package list full: {} .vgp file(s) not shown.", left_out);
}

uint32_t EnsureBlock() {
    if (!g_block) {
        auto* memory = larecomp::guest::AddressSpace();
        g_block = memory ? memory->SystemHeapAlloc(kBlockBytes, 16) : 0;
    }
    return g_block;
}

bool ApplyVgpPackage(uint8_t* base, const VgpPackage& package) {
    if (!EnsureBlock()) return false;
    std::memset(base + g_block, 0, kBlockBytes);
    base[g_block] = 1;
    for (uint32_t slot = 0; slot < kBlockLayers; ++slot)  // shape 0xFFFF = empty
        std::memset(base + g_block + 4 + kLayerStride * slot + 16, 0xFF, 2);

    // The numbers of player-made decals are the exporter's: their pictures come along,
    // and one that does not is left out rather than shown as some other picture.
    std::map<uint16_t, uint16_t> decals;
    if (!package.decals.empty())
        decals = larecomp::decals::ReadFileSection(package.decals.data(), package.decals.size(),
                                                   package.name);
    uint32_t written = 0, dropped = 0;
    for (uint32_t s = 0; s < kVinylSurfaces; ++s) {
        const uint32_t cap = ReadGuestU32(base, kCapsTable + s * 4);
        const uint32_t off = ReadGuestU32(base, kOffsetsTable + s * 4);
        for (VgpLayer layer : package.layers[s]) {
            if (LayerIsDecal(layer.bytes)) {
                const auto it = decals.find(LayerShape(layer.bytes));
                if (it == decals.end()) {
                    ++dropped;
                    continue;
                }
                layer.bytes[16] = uint8_t(it->second >> 8);
                layer.bytes[17] = uint8_t(it->second);
            }
            if (layer.idx >= cap || off + layer.idx >= kBlockLayers) {
                ++dropped;
                continue;
            }
            std::memcpy(base + g_block + 4 + kLayerStride * (off + layer.idx), layer.bytes,
                        kLayerStride);
            ++written;
        }
    }
    larecomp::guest::Call<void>(__imp__rex_sub_8269CA20, g_block);
    LARECOMP_APP_INFO("[Vinyl] Applied {} layers ({} dropped: over the cap, or a decal without its picture), made for '{}'.", written,
                      dropped, package.car);
    return true;
}

// The .vgp bytes of the car on screen, waiting for a name. Game thread only.
std::vector<uint8_t> g_export;

// What the box is to say, shown on the next UI tick. Game thread only.
std::string g_notice;

template <typename... Args>
uint32_t CallAt(uint32_t address, Args... args) {
    auto* rt = REX_RUNTIME();
    PPCFunc* fn = rt ? rt->FindFunction(address).value_or(nullptr) : nullptr;
    return fn ? larecomp::guest::Call<uint32_t>(fn, static_cast<uint32_t>(args)...) : 0;
}

void ShowNotice(uint8_t* base, const std::string& text) {
    static uint32_t name = 0;
    if (!name) {
        auto* mem = larecomp::guest::AddressSpace();
        name = mem ? mem->SystemHeapAlloc(32, 16) : 0;
        if (!name) return;
        std::snprintf(reinterpret_cast<char*>(base + name), 32, "%s", kNoticeState);
    }
    mcla_menu::SetGameText(kNoticeTitleKey, "VINYL EXPORT");
    mcla_menu::SetGameText(kNoticeTextKey, text.substr(0, 127).c_str());

    const uint32_t ui = ReadGuestU32(base, kUiManagerPtr);
    const uint32_t nav = ui ? ReadGuestU32(base, ui + 52) : 0;
    const uint32_t state = nav ? CallAt(kFindStateFn, nav + 4, name) : 0;
    if (!state) {
        LARECOMP_APP_ERROR("[Vinyl] Export: no message box to show \"{}\" in.", text);
        return;
    }
    const uint32_t vtbl = ReadGuestU32(base, state);
    CallAt(ReadGuestU32(base, vtbl + kStateActivate), state);
    CallAt(ReadGuestU32(base, vtbl + kStateFocus), state, 1u);
    CallAt(ReadGuestU32(base, vtbl + kStateShow), state, 1u);
}

// Takes the current car's layers and asks for a name.
void StartExport(uint8_t* base) {
    using larecomp::guest::Call;
    auto* mem = larecomp::guest::AddressSpace();
    if (!mem || !EnsureBlock()) return;
    const uint32_t player =
        Call<uint32_t>(__imp__rex_sub_822A3998, ReadGuestU32(base, kPlayers), 0);
    const uint32_t vehicle = player ? ReadGuestU32(base, player + 48) : 0;
    if (!vehicle) {
        LARECOMP_APP_ERROR("[Vinyl] Export: no car.");
        return;
    }
    std::memset(base + g_block, 0, kBlockBytes);
    Call<void>(__imp__rex_sub_8269C960, g_block);

    const std::string car = ReadCarName(mem, vehicle);
    std::vector<uint8_t> out;
    auto put32 = [&](uint32_t v) {
        out.push_back(v & 0xFF);
        out.push_back((v >> 8) & 0xFF);
        out.push_back((v >> 16) & 0xFF);
        out.push_back((v >> 24) & 0xFF);
    };
    put32(kVgpMagic);
    put32(kVgpVersion);
    put32(static_cast<uint32_t>(car.size()));
    out.insert(out.end(), car.begin(), car.end());
    put32(kVinylSurfaces);

    // Per surface {cap, used, [localIdx u32 + 20 raw bytes]...}.
    uint32_t total = 0, unknown = 0, per_surface[kVinylSurfaces] = {};
    std::vector<uint16_t> decals;
    for (uint32_t s = 0; s < kVinylSurfaces; ++s) {
        const uint32_t cap = ReadGuestU32(base, kCapsTable + s * 4);
        const uint32_t off = ReadGuestU32(base, kOffsetsTable + s * 4);
        std::vector<uint32_t> used;
        for (uint32_t k = 0; k < cap && off + k < kBlockLayers; ++k) {
            const uint8_t* layer = base + g_block + 4 + kLayerStride * (off + k);
            if (layer[16] == 0xFF && layer[17] == 0xFF) continue;  // empty
            if (LayerShapeValid(layer))
                used.push_back(k);
            else
                ++unknown;
        }
        put32(cap);
        put32(static_cast<uint32_t>(used.size()));
        for (uint32_t k : used) {
            const uint8_t* layer = base + g_block + 4 + kLayerStride * (off + k);
            put32(k);
            out.insert(out.end(), layer, layer + kLayerStride);
            if (LayerIsDecal(layer)) decals.push_back(LayerShape(layer));
        }
        per_surface[s] = static_cast<uint32_t>(used.size());
        total += per_surface[s];
    }
    larecomp::decals::FileSection(decals, out);
    // Top, sides, front bumper, rear bumper.
    LARECOMP_APP_INFO("[Vinyl] Export: {} layers on the car ({}/{}/{}/{}/{}), {} left out as unknown.",
                      total, per_surface[0], per_surface[1], per_surface[2], per_surface[3],
                      per_surface[4], unknown);
    if (!total) {
        LARECOMP_APP_INFO("[Vinyl] Export: the car has no vinyls.");
        g_notice = "THIS CAR HAS NO VINYLS.";
        return;
    }
    g_export = std::move(out);

    // "vp_lam_gallardo_06" is offered as "lam gallardo 06".
    std::string name = car.rfind("vp_", 0) == 0 ? car.substr(3) : car;
    std::replace(name.begin(), name.end(), '_', ' ');
    larecomp::OpenVehicleRename(name, "EXPORT VINYL", kNameWindow);
}

void WriteExport(std::string name) {
    for (char& c : name)
        if (std::strchr("\\/:*?\"<>|", c)) c = '-';
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
    if (name.empty()) name = "vinyl";

    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::current_path(ec) / "vinyls";
    std::filesystem::create_directories(dir, ec);
    std::filesystem::path file = dir / (name + ".vgp");
    for (int n = 2; std::filesystem::exists(file, ec) && n < 1000; ++n)  // never overwrite
        file = dir / (name + " " + std::to_string(n) + ".vgp");

    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(g_export.data()),
            static_cast<std::streamsize>(g_export.size()));
    f.close();
    if (!f) {
        LARECOMP_APP_ERROR("[Vinyl] Export: could not write {}.", file.string());
        g_notice = "COULD NOT SAVE THE FILE.";
    } else {
        LARECOMP_APP_INFO("[Vinyl] Exported to {}", file.string());
        g_notice = "EXPORT SAVED!\r" + file.filename().string();
    }
}

}  // namespace

void VinylExportTick(uint8_t* base) {
    // The row's text: put back now and then, a language switch rebuilds the table.
    static uint32_t frame = 0;
    if (frame++ % 30 == 0) mcla_menu::SetGameText(kExportKey, "EXPORT TO FILE");

    std::string name;
    if (!g_export.empty() && larecomp::TakeVehicleRename(name, kNameWindow)) {
        WriteExport(name);
        g_export.clear();
    }
    if (!g_notice.empty()) {
        const std::string text = std::move(g_notice);
        g_notice.clear();
        ShowNotice(base, text);
    }
}

// Appends kExtraRows copies of the list's last row to the menu's XML, each with
// the next index. False, and nothing changed, if the text is not the game's.
bool AmendVinylMenu(std::string& text) {
    const size_t list = text.find("id=\"Vinyl_Preset_Selection\"");
    if (list == std::string::npos) return false;
    const std::string last = "garage.SetVinylPresetIndex(" + std::to_string(kXmlRows - 1) + ")";
    const size_t row = text.find(last, list);
    if (row == std::string::npos) return false;
    constexpr const char* kClose = "</state>";
    size_t at = text.find(kClose, row);
    if (at == std::string::npos) return false;
    at += std::strlen(kClose);

    // "Save Preset": a fourth row with its own accept, without the overwrite box.
    const size_t third = text.find("id=\"UserPreset3\"");
    if (third != std::string::npos) {
        const size_t end = text.find(kClose, third);
        if (end != std::string::npos && end < list) {
            const std::string row_xml =
                "\r\n    <state id=\"UserPresetFile\" desc=\"" + std::string(kExportKey) +
                "\">\r\n      <onenter expr=\"garage.SetVinylPresetIndex(" +
                std::to_string(kExportPreset) +
                ")\"></onenter>\r\n      <transition event=\"uinput.action_pressed\">"
                "\r\n        <action expr=\"game.playSound('UI_MENU_SELECT')\"></action>"
                "\r\n        <action expr=\"garage.SavePresetVinyl()\"></action>"
                "\r\n      </transition>\r\n    </state>";
            text.insert(end + std::strlen(kClose), row_xml);
            at = text.find(kClose, text.find(last, text.find("id=\"Vinyl_Preset_Selection\""))) +
                 std::strlen(kClose);
        }
    }

    // The export's message box, beside the game's own vinyl error boxes.
    const size_t box = text.find("<state id=\"VinylPasteError\"");
    if (box != std::string::npos) {
        const std::string box_xml =
            std::string("<state id=\"") + kNoticeState + "\" class=\"UIMessageBox\">"
            "\r\n    <transition event=\"uinput.cancel_pressed\"></transition>"
            "\r\n    <data name=\"title\" expr=\"" + kNoticeTitleKey + "\"></data>"
            "\r\n    <data name=\"description\" expr=\"" + kNoticeTextKey + "\"></data>"
            "\r\n    <state id=\"" + kNoticeState + "_Ok\" desc=\"Common_Ok\" class=\"UIComponent\">"
            "\r\n      <transition event=\"uinput.action_pressed\">"
            "\r\n        <action expr=\"game.playSound('UI_MENU_SELECT')\"></action>"
            "\r\n        <action expr=\"UI.DeactivateAndUnfocus(" + kNoticeState + ")\"></action>"
            "\r\n      </transition>\r\n    </state>\r\n  </state>\r\n\r\n  ";
        text.insert(box, box_xml);
        at = text.find(kClose, text.find(last, text.find("id=\"Vinyl_Preset_Selection\""))) +
             std::strlen(kClose);
    }

    std::string rows;
    for (uint32_t i = kXmlRows; i < kListRows; ++i)
        rows += "\r\n    <state type=\"Dynamic\">\r\n      <onenter expr=\"garage.SetVinylPresetIndex(" +
                std::to_string(i) +
                ")\"></onenter>\r\n      <data name=\"userdefined\" expr=\"-1\"></data>\r\n    </state>";
    text.insert(at, rows);
    return true;
}

extern "C" REX_FUNC(rex_sub_8269C960) {
    // r3 = the preset block; for our row it lies past the save's three.
    const uint32_t garage = ctx.r3.u32 - (kGaragePresets + kExportPreset * kPresetStride);
    if (ReadGuestU32(base, garage) == kGarageVtable &&
        ReadGuestU32(base, garage + kGarageRow) == kExportPreset) {
        StartExport(base);
        return;
    }
    __imp__rex_sub_8269C960(ctx, base);
}

extern "C" REX_FUNC(rex_sub_826A6BB0) {
    __imp__rex_sub_826A6BB0(ctx, base);
    AppendVgpRows(ctx, base);
}

extern "C" REX_FUNC(rex_sub_826A2520) {
    const uint32_t garage = ctx.r3.u32;
    if (ReadGuestU32(base, garage + kGarageRow) != 0xFFFFFFFFu) {
        const uint32_t state = ReadGuestU32(base, garage + kGarageRowState);
        const uint32_t value = state ? larecomp::guest::Call<uint32_t>(__imp__rex_sub_8268DA78,
                                                                       state, kUserDefinedName, 0)
                                     : 0;
        const uint32_t user = value ? ReadGuestU32(base, value + 4) : 0;
        // A negative value (one of the game's) reads as a large unsigned one.
        if (user >= kFileRow && user - kFileRow < g_packages.size() &&
            ApplyVgpPackage(base, g_packages[user - kFileRow])) {
            WriteGuestU32(base, garage + kGarageLoaded, 2);
            return;
        }
    }
    __imp__rex_sub_826A2520(ctx, base);
}
#else // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>
#include <rex/kernel/heap.h>

void Hook_CacheVinylPaint(PPCRegister& r3, PPCRegister& r4, PPCRegister& r5, PPCRegister& r6) {}
#endif // REXGLUE_HAS_XEO3_TARGET
