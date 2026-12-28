#ifndef REXGLUE_HAS_XEO3_TARGET
// ===========================================================================
// The city stays loaded while a car part or a rim waits for memory (the rules and the reason are in stream_queue.h). One line a
// minute says how full the streaming heap is.
//
// The scheduler, rage::pgQueueScheduler (*0x8286CE50): +4 the request being read, +12 its priority, +6212 set when a request found no memory (the city
// takes it as "page a sector out"), +6216 the queue (16 bytes each: request, callback, priority, user data), +6220 its length, +6260 its lock. Every
// hook here runs with that lock held. A request (pgStreamable): +4 the file's handle, +8 its size and state bits.
// ===========================================================================

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "hooks.h"
#include "hooks_internal.h"
#include "larecomp_guest.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/stream_queue.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__rex_sub_821E25B0);

namespace {

using mcla::hooks::StreamQueueRules;

constexpr uint32_t kReading = 4, kReadingPriority = 12, kNoMemory = 6212, kQueue = 6216, kQueueLength = 6220;
constexpr uint32_t kQueueCap = 2560;
constexpr uint32_t kSectorsLoaded = 0x8287C7E4;  // counted again every frame by sub_822D9DE0
constexpr int kReports = 60;

// The guest's lock covers the scheduler's hooks; this one covers the names, which are noted when a file is opened.
std::mutex g_names_lock;
std::unordered_map<uint32_t, std::string> g_names;

StreamQueueRules g_rules;
int g_reports = 0;
uint64_t g_next_status = 0, g_next_prune = 0, g_reading_since = 0;
uint32_t g_reading = 0;

uint64_t NowMs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

uint32_t ReadU16(const uint8_t* base, uint32_t address) { return uint32_t(base[address]) << 8 | base[address + 1]; }

std::string NameOf(const uint8_t* base, uint32_t request) {
    const uint32_t handle = ReadGuestU32(base, request + 4);
    std::lock_guard lock(g_names_lock);
    const auto found = g_names.find(handle);
    return found != g_names.end() ? found->second : std::format("file {:08X}", handle);
}

uint32_t KiBOf(const uint8_t* base, uint32_t request) { return (ReadGuestU32(base, request + 8) & 0x07FFFFE0u) >> 10; }

// The streaming heap, a buddy allocator (sub_821C0F80, sub_821DE388): +16 the unit, +24 the units it has, +28 the units in use, +128 the number of
// free blocks of each power of two.
std::string HeapState(const uint8_t* base) {
    constexpr uint32_t kHeap = 0x82830B50;
    const uint32_t unit_kib = ReadGuestU32(base, kHeap + 16) >> 10;
    const uint32_t units = ReadGuestU32(base, kHeap + 24), used = ReadGuestU32(base, kHeap + 28);
    uint32_t largest = 0;
    for (uint32_t order = 0; order < 16; ++order) {
        if (ReadU16(base, kHeap + 128 + 2 * order) != 0) largest = unit_kib << order;
    }
    return std::format("streaming heap {} of {} MiB in use, largest free block {} KiB", uint64_t{used} * unit_kib >> 10,
                       uint64_t{units} * unit_kib >> 10, largest);
}

void Status(const uint8_t* base, uint32_t scheduler, uint64_t now) {
    const uint32_t reading = ReadGuestU32(base, scheduler + kReading);
    if (reading != g_reading) {
        g_reading = reading;
        g_reading_since = now;
    }
    if (now >= g_next_prune) {
        g_next_prune = now + 1000;
        g_rules.Prune(now);
    }
    if (now < g_next_status) return;
    const bool first = g_next_status == 0;
    g_next_status = now + 60'000;
    if (first) return;
    std::string line = std::format("[stream] {}; {} city sectors loaded, {} requests wait, {} set aside", HeapState(base),
                                   ReadGuestU32(base, kSectorsLoaded), ReadU16(base, scheduler + kQueueLength), g_rules.AsideCount());
    if (reading != 0 && now - g_reading_since > 5000) {
        line += std::format("; {} has been read for {} s", NameOf(base, reading), (now - g_reading_since) / 1000);
    }
    MC_INFO("{}", line);
}

}  // namespace

// Called when the streamer has opened a file: `handle` is what the request keeps.
void StreamQueueNoteFile(uint32_t handle, std::string_view path) {
    if (handle == 0xFFFFFFFFu || path.empty()) return;
    std::lock_guard lock(g_names_lock);
    g_names.insert_or_assign(handle, std::string(path));
}

// sub_821D3A68 at 0x821D3E30 and sub_821D34B8 at 0x821D3520: the scheduler looks for the lowest priority and is about to weigh this request.
bool Hook_StreamPassOver(PPCRegister& request) {
    if (!larecomp::settings::stream_set_aside.Get()) return false;
    return g_rules.PassOver(request.u32, NowMs());
}

// sub_821D33B0 at 0x821D3494: the lowest priority that waits, which holds the city's sectors back while it is under 1000.
void Hook_StreamLowestWaiting(PPCRegister& scheduler, PPCRegister& lowest) {
    const uint8_t* base = larecomp::guest::Membase();
    if (!base) return;
    Status(base, scheduler.u32, NowMs());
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
        if (g_rules.OnStarted(request, now, waited)) {
            MC_INFO("[stream] {} found its memory after {:.1f} s", NameOf(base, request), double(waited) / 1000.0);
        }
        return;
    }
    // A sector keeps the game's own rule: the farther ones make room for it.
    if (base[scheduler + kNoMemory] == 0 || ReadGuestF32(base, scheduler + kReadingPriority) >= mcla::hooks::kCityPriority) return;
    const StreamQueueRules::Failed failed = g_rules.OnNoMemory(request, now);
    if (failed == StreamQueueRules::Failed::kKeepTrying) return;
    base[scheduler + kNoMemory] = 0;  // this try was only a look: no sector leaves for it
    if (failed == StreamQueueRules::Failed::kSetAside && g_rules.Report(request) && g_reports < kReports) {
        ++g_reports;
        MC_WARN("[stream] no memory for {} ({} KiB): set aside so that the city goes on loading ({}, {} city sectors loaded)", NameOf(base, request),
                KiBOf(base, request), HeapState(base), ReadGuestU32(base, kSectorsLoaded));
    }
}

#else  // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>

bool Hook_StreamPassOver(PPCRegister& request) { return false; }
void Hook_StreamLowestWaiting(PPCRegister& scheduler, PPCRegister& lowest) {}
#endif  // REXGLUE_HAS_XEO3_TARGET
