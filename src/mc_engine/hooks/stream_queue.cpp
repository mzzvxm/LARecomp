#ifndef REXGLUE_HAS_XEO3_TARGET
// ===========================================================================
// The city stays loaded while a car part or a rim waits for memory (the rules and the reason are in stream_queue.h). One line a
// minute says how full the streaming heap is.
//
// The scheduler, rage::pgQueueScheduler (*0x8286CE50): +4 the request being read, +12 its priority, +6212 set when a request found no memory (the city
// takes it as "page a sector out"), +6216 the queue (16 bytes each: request, callback, priority, user data), +6220 its length, +6260 its lock. The
// queue hooks run under that lock. Opening a file can happen outside it. A request (pgStreamable): +4 the file's handle, +8 its size and state bits.
// ===========================================================================

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#ifndef STREAM_QUEUE_HOST_TEST
#include <rex/kernel/memory_view.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "hooks.h"
#include "hooks_internal.h"
#include "larecomp_guest.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/stream_queue.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__rex_sub_821E25B0);
REX_EXTERN(__imp__rex_sub_821D3810);
#endif

namespace {

using mcla::hooks::StreamQueueRules;

constexpr uint32_t kReading = 4, kNoMemory = 6212, kQueue = 6216, kQueueLength = 6220;
constexpr uint32_t kQueueCap = 2560;
constexpr uint32_t kSectorsLoaded = 0x8287C7E4;  // counted again every frame by sub_822D9DE0
constexpr int kReports = 60;

// The guest's lock covers the scheduler's hooks; this one covers the names, which are noted when a file is opened.
std::mutex g_names_lock;
std::unordered_map<uint32_t, std::string> g_names;

// File opens can invalidate an address from outside the queue. Never call the guest under this lock.
std::mutex g_history;
StreamQueueRules g_rules;
mcla::hooks::StreamDemand g_demand;
thread_local uint32_t t_submitter = 0;
uint64_t g_sample_until = 0;
bool g_sample_valid = false;
std::atomic<size_t> g_count{};
bool g_priority_dirty = true, g_priority_waiting = false;

struct UpdateCount {
    ~UpdateCount() { g_count.store(g_rules.WaitingCount(), std::memory_order_relaxed); }
};
mcla::hooks::PlayerStreams g_player;

bool GlobalQueue(const uint8_t* base, uint32_t scheduler) {
    if (!base || !scheduler || scheduler != ReadGuestU32(base, 0x8286CE50)) return false;
    const uint32_t table = ReadGuestU32(base, scheduler);
    return table && ReadGuestU32(base, table + 4) == 0x821D3810 && ReadGuestU32(base, table + 16) == 0x821E25B0;
}

uint64_t NowMs() {
#ifdef STREAM_QUEUE_HOST_TEST
    ++clock_reads;
    return test_now;
#else
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
#endif
}

bool Enabled() {
    if (larecomp::settings::stream_set_aside.Get()) return true;
    UpdateCount count;
    return g_rules.Enabled(false);
}

int g_reports = 0;
uint64_t g_next_status = 0, g_reading_since = 0;
uint32_t g_reading = 0;

uint32_t ReadU16(const uint8_t* base, uint32_t address) { return uint32_t(base[address]) << 8 | base[address + 1]; }

std::string NameOf(uint32_t handle) {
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

enum class Event { Status, Retry, Deferred, Started };
struct Report {
    Event event;
    uint32_t handle, sectors, size = 0, queued = 0;
    size_t aside = 0;
    uint64_t duration = 0;
};

std::vector<Report> g_pending;

void ReportLater(Event event, const uint8_t* base, uint32_t request, uint64_t duration = 0) {
    if (g_pending.size() >= 64) return;
    g_pending.push_back({event, ReadGuestU32(base, request + 4), ReadGuestU32(base, kSectorsLoaded),
                         KiBOf(base, request), 0, 0, duration});
}

void Status(const uint8_t* base, uint32_t scheduler, uint64_t now) {
    const uint32_t reading = ReadGuestU32(base, scheduler + kReading);
    if (reading != g_reading) {
        g_reading = reading;
        g_reading_since = now;
    }
    if (now < g_next_status) return;
    const bool first = g_next_status == 0;
    g_next_status = now + 60'000;
    if (!first && g_pending.size() < 64) {
        g_pending.push_back({Event::Status, reading ? ReadGuestU32(base, reading + 4) : 0,
                             ReadGuestU32(base, kSectorsLoaded), 0, ReadU16(base, scheduler + kQueueLength),
                             g_rules.AsideCount(), reading ? now - g_reading_since : 0});
    }
}

void PrintReports(const std::vector<Report>& reports) {
    const auto* base = larecomp::guest::Membase();
    if (!base) return;
    for (const auto& r : reports) {
        switch (r.event) {
        case Event::Retry:
            MC_INFO("[stream] making room again for {} ({} city sectors loaded)", NameOf(r.handle), r.sectors);
            break;
        case Event::Deferred:
            MC_WARN("[stream] no memory for {} ({} KiB): set aside so that the city goes on loading ({}, {} city sectors loaded)",
                    NameOf(r.handle), r.size, HeapState(base), r.sectors);
            break;
        case Event::Started:
            MC_INFO("[stream] {} found its memory after {:.1f} s", NameOf(r.handle), double(r.duration) / 1000.0);
            break;
        case Event::Status:
            MC_INFO("[stream] {}; {} city sectors loaded, {} requests wait, {} set aside{}", HeapState(base), r.sectors,
                    r.queued, r.aside, r.duration > 5000 ? std::format("; {} has been read for {} s", NameOf(r.handle), r.duration / 1000) : "");
            break;
        }
    }
}

}  // namespace

void InitStreamQueue() {
    larecomp::cvar::RegisterChangeCallback("stream_set_aside", [](std::string_view, std::string_view) {
        std::lock_guard lock(g_history);
        UpdateCount count;
        g_rules.Reset();
        g_player = {};
        g_priority_dirty = true;
        g_sample_valid = false;
        g_sample_until = 0;
    });
}

// Only the guest frame thread walks the vehicle. Scheduler and completion
// scans share the finished selection, including during a vehicle change.
void TickStreamQueue() {
    std::vector<Report> reports;
    bool sample;
    {
        std::lock_guard lock(g_history);
        reports.swap(g_pending);
        sample = g_rules.WaitingCount() || (g_sample_until && NowMs() < g_sample_until);
        if (!sample) {
            g_sample_valid = false;
            g_sample_until = 0;
        }
    }
    if (!reports.empty()) PrintReports(reports);
    if (!sample) return;
    const auto* memory = larecomp::guest::AddressSpace();
    mcla::hooks::PlayerStreams player;
    bool valid = false;
    if (memory) {
        const rex::kernel::MemoryView view(*memory);
        bool mapped = true;
        auto word = [&](uint32_t p) {
            auto value = view.TryLoad<uint32_t>(p);
            mapped &= value.has_value();
            return value.value_or(0);
        };
        auto byte = [&](uint32_t p) {
            auto value = view.TryLoad<uint8_t>(p);
            mapped &= value.has_value();
            return value.value_or(0);
        };
        valid = (!word(0x8288DCF8) || player.Sample(word, byte)) && mapped;
    }
    std::lock_guard lock(g_history);
    UpdateCount count;
    if (!Enabled()) return;
    g_sample_valid = valid;
    if (!valid) player = {};
    if (player != g_player) {
        g_player = player;
        g_priority_dirty = true;
    }
    g_rules.Protect(g_player);
}

// Called when the streamer has opened a file: `handle` is what the request keeps.
void StreamQueueNoteFile(uint32_t handle, std::string_view path) {
    if (handle == 0xFFFFFFFFu || path.empty()) return;
    std::lock_guard lock(g_names_lock);
    if (g_names.size() >= kQueueCap && !g_names.contains(handle)) g_names.clear();
    g_names.insert_or_assign(handle, std::string(path.substr(0, 512)));
}

// Capture the caller before the scheduler acquires its lock. The priority hook
// runs under that lock for both new entries and updates to an existing entry.
extern "C" REX_FUNC(rex_sub_821D3810) {
    const auto previous = std::exchange(t_submitter, uint32_t(ctx.lr));
    __imp__rex_sub_821D3810(ctx, base);
    t_submitter = previous;
}

void Hook_StreamPriority(PPCRegister& scheduler, PPCRegister& request, PPCRegister& raw) {
    if (!GlobalQueue(larecomp::guest::Membase(), scheduler.u32)) return;
    std::lock_guard lock(g_history);
    UpdateCount count;
    g_priority_dirty = true;
    g_demand.Submit(request.u32, t_submitter, static_cast<float>(raw.f64));
    if (!g_demand.Optional(request.u32)) g_rules.Forget(request.u32);
}

// sub_821D3A68 at 0x821D3E30 and sub_821D34B8 at 0x821D3520: the scheduler looks for the lowest priority and is about to weigh this request.
bool Hook_StreamPassOver(PPCRegister& scheduler, PPCRegister& request) {
    if (!g_count.load(std::memory_order_relaxed) || !GlobalQueue(larecomp::guest::Membase(), scheduler.u32)) return false;
    std::lock_guard lock(g_history);
    if (!Enabled() || !g_rules.Tracked(request.u32)) return false;
    const auto now = NowMs();
    g_rules.Observe(now, ReadGuestU32(larecomp::guest::Membase(), 0x82830B50 + 28));
    if (g_priority_dirty) {
        g_priority_waiting = g_demand.PriorityWaiting(g_player);
        g_priority_dirty = false;
    }
    return g_rules.PassOver(request.u32, now, g_demand.OptionalCount() > g_rules.WaitingCount(), g_priority_waiting);
}

void Hook_StreamReopen(PPCRegister& request) {
    std::lock_guard lock(g_history);
    UpdateCount count;
    g_priority_dirty = true;
    g_rules.Forget(request.u32);
    g_demand.Remove(request.u32);
    if (!g_demand.OptionalCount()) {
        g_sample_valid = false;
        g_sample_until = 0;
    }
}

void Hook_StreamForget(PPCRegister& scheduler, PPCRegister& request) {
    if (GlobalQueue(larecomp::guest::Membase(), scheduler.u32)) Hook_StreamReopen(request);
}

// sub_821D33B0 at 0x821D3494: the lowest priority that waits, which holds the city's sectors back while it is under 1000.
void Hook_StreamLowestWaiting(PPCRegister& scheduler, PPCRegister& lowest) {
    const uint8_t* base = larecomp::guest::Membase();
    if (!GlobalQueue(base, scheduler.u32)) return;
    std::lock_guard lock(g_history);
    Status(base, scheduler.u32, NowMs());
    if (!Enabled() || !g_rules.AsideCount()) return;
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

// The read can also fail before allocation or at submission. Only the result
// from 821E58F0 for this request and its own segment table counts as pressure
// for deciding when to yield. A nested start gets its own result.
static thread_local mcla::hooks::StreamAttempt t_attempt;

extern "C" REX_FUNC(rex_sub_821E25B0) {
    const uint32_t scheduler = ctx.r3.u32, request = ctx.r4.u32;
    const bool selected = uint32_t(ctx.lr) == 0x821E2564 && GlobalQueue(base, scheduler);
    const auto previous = std::exchange(t_attempt, mcla::hooks::StreamAttempt{scheduler, selected ? request : 0});
    __imp__rex_sub_821E25B0(ctx, base);
    const auto attempt = std::exchange(t_attempt, previous);
    if (!selected) return;
    std::lock_guard lock(g_history);
    UpdateCount count;
    if (!ctx.r3.u32) {
        if (!attempt.allocation_failed && Enabled()) g_rules.OnReadFailure(request, NowMs());
        return;
    }
    uint64_t waited = 0;
    if (g_rules.OnStarted(request, NowMs(), waited)) {
        ReportLater(Event::Started, base, request, waited);
    }
}

void Hook_StreamAllocated(PPCRegister& owner, PPCRegister& table, PPCRegister& result) {
    t_attempt.Allocated(owner.u32, table.u32, result.u8 != 0);
}

bool Hook_StreamPublish(PPCRegister& scheduler) {
    auto* base = larecomp::guest::Membase();
    if (!base) return false;
    std::lock_guard lock(g_history);
    UpdateCount count;
    bool probe = false;
    uint32_t owner = 0;
    if (t_attempt.allocation_failed && t_attempt.scheduler == scheduler.u32) {
        const uint32_t request = t_attempt.request;
        const bool optional = Enabled() && g_demand.Optional(request);
        if (optional) g_sample_until = NowMs() + 500;
        if (optional && (g_rules.Tracked(request) || (g_sample_valid && !g_player.Contains(request)))) {
            g_rules.Observe(NowMs(), ReadGuestU32(base, 0x82830B50 + 28));
            owner = request;
            const auto failed = g_rules.OnNoMemory(request, NowMs());
            if (failed == StreamQueueRules::Failed::kTurn) {
                ReportLater(Event::Retry, base, request);
            }
            probe = failed == StreamQueueRules::Failed::kStillAside;
            if (failed == StreamQueueRules::Failed::kSetAside && g_reports < kReports) {
                ++g_reports;
                ReportLater(Event::Deferred, base, request);
            }
        }
    }
    auto& latch = base[scheduler.u32 + kNoMemory];
    if (!probe) g_rules.Published(owner, std::atomic_ref<uint8_t>(latch).load() != 0);
    mcla::hooks::PublishPressure(latch, probe);
    return true;
}

bool Hook_StreamTakePressure(PPCRegister& scheduler, PPCRegister& value, PPCRegister& city) {
    auto* base = larecomp::guest::Membase();
    if (!base) return false;
    std::lock_guard lock(g_history);
    value.u64 = mcla::hooks::TakePressure(base[scheduler.u32 + kNoMemory]);
    g_rules.CityPass(value.u8 != 0, ReadGuestU32(base, 0x82830B50 + 28), ReadGuestU32(base, kSectorsLoaded), NowMs());
    base[city.u32 - 14389] = value.u8;
    return true;
}

// The first victim was unavailable and the city's pressure threshold
// was met. A negative second index leaves it no sector it can evict.
void Hook_StreamLastCandidate(PPCRegister& index) {
    if (index.s32 >= 0) return;
    std::lock_guard lock(g_history);
    const auto* base = larecomp::guest::Membase();
    if (base && Enabled()) {
        g_rules.NoCandidate();
    }
}

#else  // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>

void Hook_StreamLastCandidate(PPCRegister&) {}
void Hook_StreamAllocated(PPCRegister&, PPCRegister&, PPCRegister&) {}
bool Hook_StreamPublish(PPCRegister&) { return false; }
bool Hook_StreamTakePressure(PPCRegister&, PPCRegister&, PPCRegister&) { return false; }
void Hook_StreamPriority(PPCRegister&, PPCRegister&, PPCRegister&) {}
void Hook_StreamForget(PPCRegister&, PPCRegister&) {}
void Hook_StreamReopen(PPCRegister&) {}
bool Hook_StreamPassOver(PPCRegister&, PPCRegister&) { return false; }
void Hook_StreamLowestWaiting(PPCRegister& scheduler, PPCRegister& lowest) {}
#endif  // REXGLUE_HAS_XEO3_TARGET
