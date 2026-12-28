// stream_queue.h without the game: which streaming requests are set aside and when they are tried again.

#include <algorithm>
#include <array>
#include <cstdio>
#include <vector>

#include "stream_queue.h"

// Compile the scheduler hooks against a small guest and a controllable clock.
#include <string_view>
#include <optional>
#include <unordered_map>
union PPCRegister { uint32_t u32; uint64_t u64; uint8_t u8; int32_t s32; double f64; };
struct TestContext { PPCRegister r3, r4; uint32_t lr; };
static uint64_t test_now, clock_reads, vehicle_reads;
static uint8_t bytes[65536];
static std::unordered_map<uint32_t, uint32_t> words;
uint32_t ReadGuestU32(const uint8_t*, uint32_t p) { return words[p]; }
float ReadGuestF32(const uint8_t*, uint32_t p) { return float(words[p]); }
namespace larecomp::guest {
uint8_t* Membase() { return bytes; }
auto* AddressSpace() { return &words; }
}
namespace rex::kernel {
struct MemoryView {
    explicit MemoryView(const decltype(words)&) {}
    template<typename T> std::optional<T> TryLoad(uint32_t p) const {
        ++vehicle_reads;
        if (p == 0x3F800014) return {};
        return T(words[p]);
    }
};
}
namespace larecomp::settings {
struct Switch { bool on = true; bool Get() const { return on; } } stream_set_aside;
}
namespace larecomp::cvar {
void RegisterChangeCallback(const char*, void (*)(std::string_view, std::string_view)) {}
}
#define REX_FUNC(name) void name(TestContext& ctx, uint8_t* base)
#define __imp__rex_sub_821D3810(ctx, base) ((void)0)
#define __imp__rex_sub_821E25B0(ctx, base) ((void)0)
#define MC_WARN(...) ((void)0)
#define MC_INFO(...) ((void)0)
#define STREAM_QUEUE_HOST_TEST
#include "stream_queue.cpp"

namespace {

using mcla::hooks::StreamQueueRules;
using Failed = StreamQueueRules::Failed;

int g_failures = 0, g_checks = 0;

void Expect(bool ok, const char* what) {
    ++g_checks;
    if (ok) return;
    std::printf("FAILED: %s\n", what);
    ++g_failures;
}

using namespace mcla::hooks;
void CheckHooks() {
    PPCRegister scheduler{512}, request{2048}, priority{}, city{18000}, value{}, index{};
    priority.f64 = 1;
    words = {{0x8286CE50, 512}, {512, 128}, {132, 0x821D3810}, {144, 0x821E25B0}};
    test_now = 1000;
    t_submitter = 0x8237547C;
    Hook_StreamPriority(scheduler, request, priority);
    TickStreamQueue();
    Expect(!Hook_StreamPassOver(scheduler, request) && !clock_reads && !vehicle_reads, "idle scan skips the clock and vehicle");
    t_attempt = {512, 2048, true};
    Hook_StreamPublish(scheduler);
    words[0x8288DCF8] = 0x3F800000;
    TickStreamQueue();
    Expect(!g_sample_valid && vehicle_reads, "an unmapped owner invalidates the sample");
    words[0x8288DCF8] = 0;
    Hook_StreamPublish(scheduler);
    TickStreamQueue();
    const auto reads = vehicle_reads;
    Hook_StreamPublish(scheduler);
    words[kSectorsLoaded] = 3;
    Hook_StreamTakePressure(scheduler, value, city);
    Hook_StreamPublish(scheduler);
    index.s32 = -1;
    words[kSectorsLoaded] = 1;
    Hook_StreamTakePressure(scheduler, value, city);
    Hook_StreamLastCandidate(index);
    Hook_StreamPublish(scheduler);
    Expect(Hook_StreamPassOver(scheduler, request) && vehicle_reads == reads, "worker uses the frame snapshot and defers only after proof");
    test_now += 61000;
    for (auto caller : {0x82373290, 0x8237547C, 0x823754A8, 0x82375610, 0x8237563C}) {
        PPCRegister part{3000};
        t_submitter = caller;
        Hook_StreamPriority(scheduler, part, priority);
        Expect(g_demand.Optional(3000) && Hook_StreamPassOver(scheduler, request) &&
               !Hook_StreamPassOver(scheduler, part), "a fresh vehicle read stays ahead of retries");
        Hook_StreamForget(scheduler, part);
    }
    for (auto caller : {0x823D432C, 0x823C5AAC, 0x821FBA18, 0x823714A4, 0x82372F68, 0x82213CF4}) {
        PPCRegister other{3000};
        t_submitter = caller;
        Hook_StreamPriority(scheduler, other, priority);
        Expect(!g_demand.Optional(3000) && Hook_StreamPassOver(scheduler, request) && !Hook_StreamPassOver(scheduler, other),
               "a required dependency stays eligible on both scans while the city is stopped");
        Hook_StreamForget(scheduler, other);
    }
    Expect(!Hook_StreamPassOver(scheduler, request) && vehicle_reads == reads, "last queued read gets a quiet attempt");
    words.insert({{100020, 110000}, {110080, 120000}, {110132, 130000}, {120032, 140000},
                  {0x8288E010, 150000}, {150000, 1}, {150004, 1}, {150028, 160000}, {150032, 170000},
                  {150044, 180000}, {150048, 190000}, {140000, 2048}});
    words[0x8288DCF8] = 100000;
    TickStreamQueue();
    Expect(!g_count.load() && g_player.Contains(2048), "a new frame protects a newly shared player read");
    Hook_StreamForget(scheduler, request);
    Expect(!g_count.load() && !Hook_StreamPassOver(scheduler, request), "removal clears the last cached deferral");
}

void CheckFrameGaps() {
    PPCRegister scheduler{512}, request{2048}, priority{}, city{18000}, value{}, index{};
    priority.f64 = 1;
    index.s32 = -1;
    words[0x8288DCF8] = 0;
    words[kSectorsLoaded] = 1;
    for (int gap : {3, 10}) {
        test_now = 100000;
        t_submitter = 0x8237547C;
        Hook_StreamPriority(scheduler, request, priority);
        t_attempt = {512, 2048, true};
        for (int frame = 0; frame <= gap * 2; ++frame) {
            test_now = 100000 + frame * 1000 / 240;
            TickStreamQueue();
            if (frame % gap) continue;
            Hook_StreamPublish(scheduler);
            Hook_StreamTakePressure(scheduler, value, city);
            Hook_StreamLastCandidate(index);
        }
        Expect(g_count.load() == 1, "sampling survives frames between failed reads at 240 fps");
        Hook_StreamReopen(request);
    }
    for (int hook = 0; hook < 3; ++hook) {
        g_rules.Published(2048, false);
        g_rules.CityPass(true, 180, 1, test_now);
        g_rules.NoCandidate();
        g_rules.OnNoMemory(2048, test_now);
        g_count.store(1);
        larecomp::settings::stream_set_aside.on = false;
        bool passed = false;
        if (!hook) passed = Hook_StreamPassOver(scheduler, request);
        if (hook == 1) Hook_StreamLowestWaiting(scheduler, value);
        if (hook == 2) Hook_StreamLastCandidate(index);
        Expect(!passed && !g_count.load(), "a disabled hook clears the count before callback delivery");
        larecomp::settings::stream_set_aside.on = true;
    }
}

void CheckPlayer() {
    using namespace mcla::hooks;
    std::unordered_map<uint32_t, uint32_t> memory{
        {0x8288DCF8, 100000}, {100020, 110000}, {110080, 120000}, {110132, 130000}, {120032, 140000},
        {132144, 3}, {140040, 555}, {0x8288E010, 150000}, {105964, 2}, {105968, 1},
        {150000, 3}, {150004, 2}, {150028, 160000}, {150032, 170000}, {150044, 180000}, {150048, 190000}};
    auto read = [&](uint32_t address) { return memory[address]; };
    PlayerStreams player;
    Expect(player.Sample(read, read) && player.Contains(555) && player.Contains(160032) &&
           player.Contains(170032) && player.Contains(180016) && player.Contains(190016) &&
           !player.Contains(160016), "protect the selected parts and both wheel pairs by address");
    for (auto offset : {6600u, 6604u, 6608u, 6612u, 6616u, 6624u}) memory[140000 + offset] = offset;
    Expect(player.Sample(read, read) && player.table == 140000 && player.Contains(6600) &&
           player.Contains(6604) && player.Contains(6608) && player.Contains(6612) &&
           player.Contains(6616) && player.Contains(6624), "sample all six player body and texture streams");
    memory[0x8288DCF8] = 0;
    player.Sample(read, read);
    memory[0x8288DCF8] = 100000;
    const bool cleared = !player.car && !player.table && !player.Contains(6600);
    memory[120032] = 141000;
    memory[147600] = 888;
    Expect(cleared && player.Sample(read, read) && player.table == 141000 && player.Contains(888) &&
           !player.Contains(555), "garage exit uses the first new player table");
    memory[120032] = 140000;
    memory[105964] = UINT32_MAX;
    Expect(!player.Sample(read, read), "an unsettled primary wheel clears the selection");
    memory[105964] = 3;
    const bool invalid = !player.Sample(read, read);
    memory[105964] = 1;
    Expect(invalid && player.Sample(read, read) && player.Contains(160016) && !player.Contains(160032),
           "an unknown wheel keeps original handling until a valid selection replaces it");
    memory[105964] = 300;
    memory[150000] = 301;
    memory[105968] = UINT32_MAX;
    Expect(player.Sample(read, read) && player.Contains(164800) && player.Contains(180000) &&
           player.Contains(190016) && player.Contains(555), "extended rims and an unsettled second selection");
    memory[150048] = 0;
    Expect(!player.Sample(read, read) && !player.Contains(555) && !player.Contains(164800), "discard a partial sample");
    memory[150048] = 190000;
    memory[120041] = 1;
    memory[132198] = 9;
    memory[146596] = 757;
    Expect(player.Sample(read, read) && player.Contains(757), "last LOD of the last slot on a 55-slot car");
    memory[132198] = 10;
    Expect(!player.Sample(read, read), "reject an invalid selection in the last slot");
    memory[132198] = 9;
    for (auto field : {0x8288DCF8u, 100020u, 110080u, 110132u, 120032u, 0x8288E010u}) {
        const auto saved = memory[field];
        memory[field] = 0xDFFFFFFC;
        bool crossed = false;
        auto guarded = [&](uint32_t p) { crossed |= p >= 0xDFFFFFFC; return read(p); };
        Expect(!player.Sample(guarded, guarded) && !crossed, "validate the entire guest object before reading");
        memory[field] = saved;
    }
    int changes = 0;
    auto changing = [&](uint32_t p) { return p == 105964 ? unsigned(++changes) : read(p); };
    Expect(!player.Sample(changing, read) && !player.Contains(555), "reject a changing selection");
}


struct Frame {
    uint32_t selected;
    int sectors;
    bool pressure, gate;
    bool operator==(const Frame&) const = default;
};

// Both schedulers scan backwards. The city uses raw priority, consumes
// last frame's pressure, and may refill as soon as the gate opens.
struct Game {
    StreamQueueRules rules;
    StreamDemand demand;
    PlayerStreams player;
    std::vector<uint32_t> queue;
    std::array<int, 12> needs{}, attempts{};
    int frame = 0, sectors = 80, pressure = 0, extra = 0;
    bool original = false, enabled = true;
    uint8_t latch = 0;

    uint64_t Now() const { return 1000 + frame * 1000ull / 60; }
    bool Active() { return !original && rules.Enabled(enabled); }

    void Add(uint32_t id, int room) {
        queue.push_back(id);
        needs[id] = room;
        demand.Submit(id, 0x82373290, 999.9f);
    }

    void Remove(uint32_t id) {
        rules.Forget(id);
        demand.Remove(id);
        std::erase(queue, id);
    }

    uint32_t Scan(bool completion) {
        uint32_t winner = 0;
        float lowest = 10000;
        for (auto i = queue.rbegin(); i != queue.rend(); ++i) {
            if (Active() && demand.Optional(*i) && !player.Contains(*i)) {
                if (rules.PassOver(*i, Now(), demand.OptionalCount() > rules.WaitingCount(), demand.PriorityWaiting(player))) continue;
            }
            const float adjusted = 999.9f + (completion ? 0.5f : 0.25f) * (*i % 2);
            if (adjusted < lowest) {
                winner = *i;
                lowest = adjusted;
            }
        }
        return winner;
    }

    Frame Step(bool busy = false) {
        const bool signal = TakePressure(latch);
        rules.CityPass(signal, 100 + sectors - extra, sectors, Now());
        pressure = signal ? pressure + 1 : 0;
        bool open = true;
        for (auto id : queue) {
            if (player.Contains(id)) rules.Forget(id);
            open &= Active() && rules.Aside(id);
        }
        if (pressure >= 3 && frame % 4 == 0) {
            if (sectors) --sectors;
            else if (!open && Active()) rules.NoCandidate();
        } else if (open && !signal && frame % 10 == 0 && sectors < 80) {
            ++sectors;
        }
        const auto id = Scan(frame % 2);
        if (!busy && id) {
            ++attempts[id];
            if (80 - sectors + extra >= needs[id]) {
                uint64_t waited;
                rules.OnStarted(id, Now(), waited);
                Remove(id);
            } else {
                const bool eligible = Active() && demand.Optional(id) && !player.Contains(id);
                const bool probe = eligible && rules.OnNoMemory(id, Now()) == Failed::kStillAside;
                if (!probe) rules.Published(eligible ? id : 0, latch != 0);
                PublishPressure(latch, probe);
            }
        }
        ++frame;
        return {id, sectors, bool(latch), open};
    }

    void Run(int frames) { while (frames--) Step(); }
};

void CheckCity(bool reverse) {
    Game slow, reference;
    reference.original = true;
    slow.Add(1, 70);
    reference.Add(1, 70);
    bool same = true;
    for (int i = 0; i < 1500; ++i) same &= slow.Step() == reference.Step();
    Expect(same && slow.queue.empty() && slow.sectors == 80, "allow 70 evictions in a row before the city refills");

    Game s;
    for (unsigned i = 1; i <= 8; ++i) s.Add(reverse ? 9 - i : i, 200);
    int minimum = s.sectors;
    for (int i = 0; i < 1500; ++i) minimum = std::min(minimum, s.Step().sectors);
    Expect(minimum == 0 && s.rules.AsideCount() == 8 && s.sectors == 80,
           "eight exhausted requests let the city refill after every candidate was tried");
    auto before = s.attempts;
    Game later = s;
    later.frame += 3600;
    const auto first = later.Scan(false);
    later.Step();
    later.Run(1100);
    later.frame += 3600;
    later.Run(8);
    const auto second = later.Scan(false);
    Expect(second && second != first && later.Scan(true) == second && !later.rules.Aside(second),
           "after another exhaustion the next file gets pressure");

    Game busy = s;
    busy.frame += 3600;
    for (int i = 0; i < 100; ++i) busy.Step(true);
    const auto next = busy.Scan(false);
    Expect(next && busy.Scan(true) == next && before == busy.attempts && busy.rules.AsideCount() == 8,
           "a busy scan cannot spend or promote a retry");
    Game takeover = busy;
    takeover.Step();
    takeover.Add(9, 0);
    takeover.player.objects[takeover.player.count++] = 9;
    Expect(takeover.Step().selected == 9 && takeover.Scan(true) == next, "player preempts a turn without spending it");
    busy.needs[next] = 70;
    // The released request competes at its own priority. A fresh
    // request must remain eligible even during a pressure turn.
    busy.Add(10, 0);
    Expect(busy.Step().selected == 10 && busy.attempts[10] == 1, "a fresh read starts before a due turn");
    busy.Run(600);
    Expect(!busy.demand.Optional(next) && !busy.demand.Optional(10), "both reads finish after more paging");
    busy.Run(1000);
    Expect(busy.sectors == 80 && busy.rules.AsideCount() == 7, "city refills between turns");

    s.extra = 1;
    s.needs[3] = 1;
    s.Run(140);
    Expect(!s.rules.Aside(3) && s.queue.size() == 7 && s.sectors == 80,
           "memory released elsewhere wakes a waiting part without making the city smaller");
    s.Remove(1);
    s.Add(1, 1);
    Expect(!s.rules.Aside(1) && s.Step().selected == 1 && s.queue.size() == 6,
           "cancel and immediate reuse of a request and handle start clean");

    Game off = s;
    off.enabled = false;
    Game stock = s;
    stock.original = true;
    stock.rules.Reset();
    same = true;
    for (int i = 0; i < 600; ++i) same &= off.Step(i % 13 == 0) == stock.Step(i % 13 == 0);
    Expect(same && !off.rules.AsideCount() && !off.sectors, "switching off restores the original trace on every frame");

    for (bool own : {false, true}) {
        Game mixed = s;
        Game alone;
        alone.original = true;
        alone.frame = mixed.frame;
        mixed.extra = alone.extra = 0;
        mixed.Add(9, 2);
        alone.Add(9, 2);
        if (own) mixed.player.objects[mixed.player.count++] = 9;
        {
            mixed.frame += 3600;
            alone.frame += 3600;
        }
        same = true;
        while (!alone.queue.empty() && alone.attempts[9] < 30) same &= mixed.Step() == alone.Step();
        Expect(same && mixed.attempts[9] == alone.attempts[9] && !mixed.demand.Optional(9),
               own ? "the player's part gets the original frames beside a stuck rim" :
                     "a healthy part gets the original frames beside a stuck rim");
    }
    s.player.objects[s.player.count++] = 2;
    s.Run(400);
    Expect(!s.rules.Aside(2) && s.Scan(true) == 2 && s.attempts[2] > before[2] + 390,
           "a shared rim selected by the player cannot stay aside or be deferred again");
}

void CheckEmptyCity() {
    StreamQueueRules rules;
    bool healthy = true;
    for (int ms = 0; ms < 1000; ms += 10) {
        rules.Published(1, false);
        rules.CityPass(true, 180, 0, ms);
        rules.NoCandidate();
        healthy &= rules.OnNoMemory(1, ms) == Failed::kKeepTrying;
    }
    uint64_t waited = 0;
    rules.OnStarted(1, 999, waited);
    for (int ms = 1000; ms <= 2000; ms += 10) {
        rules.Published(2, false);
        rules.CityPass(true, 180, 0, ms);
        rules.NoCandidate();
        rules.OnNoMemory(2, ms);
        if (ms < 2000) healthy &= !rules.Aside(2);
    }
    Expect(healthy && rules.Aside(2), "empty startup gives each file a second then lets the street start");

    for (int hz : {30, 240}) {
        rules.Reset();
        for (unsigned i = 1; i <= 40; ++i) {
            rules.Published(i, false);
            rules.CityPass(true, 180, 1, i);
            rules.NoCandidate();
            rules.OnNoMemory(i, i);
        }
        int attempts = 0;
        for (int frame = 0; frame < hz * 2; ++frame) {
            const int now = 1000 + frame * 1000 / hz + (frame >= hz ? 500 : 0);
            if (frame < hz) rules.CityPass(false, 180, 0, now);
            for (unsigned id = 1; id <= 40; ++id) {
                if (rules.PassOver(id, now)) continue;
                rules.OnNoMemory(id, now);
                ++attempts;
                break;
            }
            if (frame == hz - 1)
                Expect(attempts == 4, "forty quiet reads leave refill slots at both city rates");
        }
        Expect(attempts == 8, "a stopped city rotates on one queue clock");
    }
}

void CheckWaits() {
    Game stopped;
    stopped.Add(4, 200);
    stopped.Add(3, 200);
    stopped.Run(1500);
    stopped.frame += 3600;
    auto& rules8 = stopped.rules;
    const auto now = stopped.Now();
    rules8.CityPass(false, 180, 80, now);
    const auto front = stopped.Scan(true);
    Expect(front && rules8.OnNoMemory(front, now) == Failed::kTurn, "begin paging before the city stops");
    rules8.Observe(now + 501, 178);
    const auto next = front == 4 ? 3u : 4u;
    Expect(!rules8.Due(now + 501) && rules8.Aside(front) && rules8.PassOver(next, now + 501),
           "a stopped pass ends active pressure");
    Expect(rules8.OnNoMemory(front, now + 502) == Failed::kStillAside &&
           rules8.PassOver(next, now + 503) && !rules8.PassOver(next, now + 752) && rules8.PassOver(front, now + 503),
           "the other read gets the next quiet attempt without a city pass");
    rules8.OnReadFailure(next, now + 753);
    Expect(rules8.PassOver(front, now + 754), "quiet attempts apply a cooldown");
    rules8.Observe(now + 754, 170);
    Expect(!rules8.PassOver(front, now + 754), "a scheduler release wakes the rotated front");
    rules8.CityPass(false, 178, 80, now + 755);
    Expect(rules8.Due(now + 755), "a resumed city can page again");
    rules8.OnNoMemory(front, now + 756);
    rules8.CityPass(false, 90, 0, now + 757);
    Expect(!rules8.Due(now + 757) && rules8.Aside(front) &&
           rules8.OnNoMemory(front, now + 758) == Failed::kStillAside,
           "a ticking but empty new scene cannot hold an active turn");

    StreamDemand demand;
    demand.Submit(1, 0x8237547C, 1);
    demand.Submit(1, 0x82372F68, 1);
    demand.Submit(1, 0x8237547C, 1);
    Expect(!demand.Optional(1), "a required update protects a shared read");
    demand.Remove(1);
    demand.Submit(1, 0x8237547C, 1);
    Expect(demand.Optional(1), "reuse drops the required classification");

    StreamQueueRules rules;
    rules.Published(1, false);
    rules.CityPass(true, 90, 1, 1000);
    rules.NoCandidate();
    rules.Enabled(false);
    Expect(rules.OnNoMemory(1, 1000) == Failed::kKeepTrying, "disabling clears outstanding evidence");
    for (int i = 0; i < 8; ++i) {
        rules.Published(1, false);
        rules.CityPass(true, 178, 0, 1000 + i);
        rules.NoCandidate();
        Expect(rules.OnNoMemory(1, 1010 + i) == Failed::kKeepTrying, "a scene starting empty cannot establish exhaustion");
    }
    rules.Published(1, false);
    rules.CityPass(true, 178, 2, 1020);
    rules.NoCandidate();
    Expect(rules.OnNoMemory(1, 1030) == Failed::kSetAside, "resident sectors need not be evictable");
    rules.Reset();
    rules.Published(1, false);
    rules.Published(2, true);
    rules.CityPass(true, 90, 1, 1000);
    rules.NoCandidate();
    bool mixed = true;
    for (int i = 0; i < 100; ++i) mixed &= rules.OnNoMemory(2, 1000 + 20 * i) == Failed::kKeepTrying;
    Expect(mixed, "pressure must have a unique owner");
    rules.Reset();
    rules.Published(1, false);
    rules.CityPass(true, 90, 1, 1000);
    rules.NoCandidate();
    Expect(rules.OnNoMemory(2, 1010) == Failed::kKeepTrying &&
           rules.OnNoMemory(1, 1010) == Failed::kSetAside, "only the same request can confirm exhaustion");
    rules.CityPass(false, 90, 0, 1000);
    Expect(rules.Aside(1) && !rules.PassOver(1, 1500), "a sector leaving can change the layout even at equal heap use");
    rules.OnReadFailure(1, 1500);
    Expect(rules.PassOver(1, 1501), "an unsuccessful read spends one retry");
    rules.Forget(1);
    Expect(!rules.PassOver(1, 1502) && rules.OnNoMemory(1, 1502) == Failed::kKeepTrying &&
           rules.OnNoMemory(1, 1503) == Failed::kKeepTrying, "reuse also clears pending exhaustion");
}
}  // namespace

int main() {
    CheckHooks();
    CheckFrameGaps();
    CheckPlayer();
    CheckCity(false);
    CheckCity(true);
    CheckWaits();
    CheckEmptyCity();
    {
        uint8_t latch = 1;
        StreamAttempt attempt{1000, 7};
        attempt.Allocated(8, 1044, false);
        attempt.Allocated(7, 1045, false);
        Expect(!attempt.allocation_failed, "a stale signal and another allocation cannot charge a request");
        attempt.Allocated(7, 1044, true);
        PublishPressure(latch, attempt.allocation_failed);
        Expect(TakePressure(latch) == 1, "failed read submission after allocation still signals");
        attempt.Allocated(7, 1044, false);
        PublishPressure(latch, attempt.allocation_failed);
        const bool quiet = !TakePressure(latch);
        PublishPressure(latch, false);
        PublishPressure(latch, attempt.allocation_failed);
        Expect(quiet && TakePressure(latch) == 1 && !TakePressure(latch),
               "a quiet probe leaves only the earlier sector failure for the city");
    }
    if (g_failures != 0) return 1;
    std::printf("stream_queue: all %d checks passed\n", g_checks);
    return 0;
}
