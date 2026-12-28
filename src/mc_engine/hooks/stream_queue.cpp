#ifndef REXGLUE_HAS_XEO3_TARGET
// ===========================================================================
// The city stays loaded while a car part or a rim waits for memory (the rules and the reason are in stream_queue.h).
//
// The scheduler, rage::pgQueueScheduler (*0x8286CE50): +4 the request being read, +12 its priority, +6212 set when a request found no memory (the city
// takes it as "page a sector out"), +6216 the queue (16 bytes each: request, callback, priority, user data), +6220 its length, +6260 its lock. Every
// hook here runs with that lock held. A request (pgStreamable): +4 the file's handle, +8 its size and state bits.
// ===========================================================================

#include <algorithm>
#include <chrono>
#include <cstdint>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "hooks.h"
#include "hooks_internal.h"
#include "larecomp_guest.h"
#include "mc_engine/hooks/stream_queue.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__rex_sub_821E25B0);

namespace {

using mcla::hooks::StreamQueueRules;

constexpr uint32_t kReadingPriority = 12, kNoMemory = 6212, kQueue = 6216, kQueueLength = 6220;
constexpr uint32_t kQueueCap = 2560;

StreamQueueRules g_rules;
uint64_t g_next_prune = 0;

uint64_t NowMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

uint32_t ReadU16(const uint8_t* base, uint32_t address) { return uint32_t(base[address]) << 8 | base[address + 1]; }

}  // namespace

// sub_821D3A68 at 0x821D3E30 and sub_821D34B8 at 0x821D3520: the scheduler looks for the lowest priority and is about to weigh this request.
bool Hook_StreamPassOver(PPCRegister& request) {
    if (!larecomp::settings::stream_set_aside.Get()) return false;
    return g_rules.PassOver(request.u32, NowMs());
}

// sub_821D33B0 at 0x821D3494: the lowest priority that waits, which holds the city's sectors back while it is under 1000.
void Hook_StreamLowestWaiting(PPCRegister& scheduler, PPCRegister& lowest) {
    const uint8_t* base = larecomp::guest::Membase();
    if (!base) return;
    if (const uint64_t now = NowMs(); now >= g_next_prune) {
        g_next_prune = now + 1000;
        g_rules.Prune(now);
    }
    if (g_rules.AsideCount() == 0 || !larecomp::settings::stream_set_aside.Get()) return;
    const uint32_t queue = ReadGuestU32(base, scheduler.u32 + kQueue);
    const uint32_t length = std::min(ReadU16(base, scheduler.u32 + kQueueLength), kQueueCap);
    float low = 10000.0f;  // the game's value for an empty queue
    for (uint32_t i = 0; i < length; ++i) {
        const uint32_t entry = queue + 16 * i;
        const float priority = ReadGuestF32(base, entry + 8);
        if (priority < low && !g_rules.Aside(ReadGuestU32(base, entry))) low = priority;
    }
    lowest.f64 = low;
}

// pgStreamer's start of a request (r3 = the scheduler, r4 = the request): r3 comes back 0 when there was no memory for it.
extern "C" REX_FUNC(rex_sub_821E25B0) {
    const uint32_t scheduler = ctx.r3.u32, request = ctx.r4.u32;
    __imp__rex_sub_821E25B0(ctx, base);
    if (!larecomp::settings::stream_set_aside.Get()) return;
    const uint64_t now = NowMs();
    if (ctx.r3.u32 != 0) {
        uint64_t waited = 0;
        g_rules.OnStarted(request, now, waited);
        return;
    }
    // A sector keeps the game's own rule: the farther ones make room for it.
    if (base[scheduler + kNoMemory] == 0 || ReadGuestF32(base, scheduler + kReadingPriority) >= mcla::hooks::kCityPriority) return;
    if (g_rules.OnNoMemory(request, now) == StreamQueueRules::Failed::kKeepTrying) return;
    base[scheduler + kNoMemory] = 0;  // this try was only a look: no sector leaves for it
}

#else  // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>

bool Hook_StreamPassOver(PPCRegister& request) { return false; }
void Hook_StreamLowestWaiting(PPCRegister& scheduler, PPCRegister& lowest) {}
#endif  // REXGLUE_HAS_XEO3_TARGET
