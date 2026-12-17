// A check that needs no game: the history of loaded and unloaded modules the crash report reads (crash_module_ring.h).
// Build: cmake --build <build dir> --target larecomp_crash_module_ring_test, then run it; exit 0 = passed.
// The loader notification that fills the ring on Windows is checked by a crash with a thread that starts in an unloaded DLL.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "crash_module_ring.h"

using namespace larecomp::crash;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failed;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

void TestCovering() {
    ModuleRing ring;
    ModuleEvent e;
    CHECK(ring.Count() == 0);
    CHECK(!ring.FindCovering(0x1000, ModuleEvent::kUnloaded, &e));
    ring.Record(ModuleEvent::kLoaded, 0x7FFE6FDE0000ull, 0x3C000, "amdihk64.dll", 1000, 7);
    ring.Record(ModuleEvent::kUnloaded, 0x7FFE6FDE0000ull, 0x3C000, "amdihk64.dll", 5000, 9);
    ring.Record(ModuleEvent::kUnloaded, 0x7FFE70000000ull, 0x1000, "other.dll", 6000, 9);
    CHECK(ring.Count() == 3);
    // The unload is found for an address inside; the load alone is not "unloaded".
    CHECK(ring.FindCovering(0x7FFE6FDE6E60ull, ModuleEvent::kUnloaded, &e));
    CHECK(std::string(e.name) == "amdihk64.dll");
    CHECK(e.base == 0x7FFE6FDE0000ull && e.size == 0x3C000 && e.thread == 9 && e.when_us == 5000);
    CHECK(e.kind == ModuleEvent::kUnloaded);
    // The first byte is inside, the first byte after the image is not, and the byte before is not.
    CHECK(ring.FindCovering(0x7FFE6FDE0000ull, ModuleEvent::kUnloaded, &e));
    CHECK(ring.FindCovering(0x7FFE6FE1BFFFull, ModuleEvent::kUnloaded, &e));
    CHECK(!ring.FindCovering(0x7FFE6FE1C000ull, ModuleEvent::kUnloaded, &e));
    CHECK(!ring.FindCovering(0x7FFE6FDDFFFFull, ModuleEvent::kUnloaded, &e));
    // Loaded events are found only when asked for.
    CHECK(ring.FindCovering(0x7FFE6FDE6E60ull, ModuleEvent::kLoaded, &e) && e.when_us == 1000);
}

void TestNewestWins() {
    ModuleRing ring;
    // The same address range used by two modules in turn: the later unload is the answer.
    ring.Record(ModuleEvent::kUnloaded, 0x10000, 0x40000, "first.dll", 100, 1);
    ring.Record(ModuleEvent::kUnloaded, 0x10000, 0x40000, "second.dll", 200, 2);
    ModuleEvent e;
    CHECK(ring.FindCovering(0x10100, ModuleEvent::kUnloaded, &e) && std::string(e.name) == "second.dll");
}

void TestWrap() {
    ModuleRing ring;
    const uint64_t total = ModuleRing::kSlots * 2 + 10;
    for (uint64_t i = 0; i < total; ++i) {
        ring.Record(ModuleEvent::kLoaded, 0x100000 + i * 0x10000, 0x10000, "m.dll", i, 1);
    }
    CHECK(ring.Count() == total);
    ModuleEvent e;
    CHECK(!ring.Read(0, &e));  // overwritten
    CHECK(!ring.Read(total - ModuleRing::kSlots - 1, &e));
    CHECK(ring.Read(total - ModuleRing::kSlots, &e) && e.when_us == total - ModuleRing::kSlots);
    CHECK(ring.Read(total - 1, &e) && e.when_us == total - 1);
    CHECK(!ring.Read(total, &e));  // not recorded yet
    CHECK(!ring.FindCovering(0x100000, ModuleEvent::kLoaded, &e));  // the oldest range is gone
    CHECK(ring.FindCovering(0x100000 + (total - 1) * 0x10000 + 5, ModuleEvent::kLoaded, &e));
}

void TestNames() {
    char out[ModuleEvent::kNameBytes];
    NarrowName(L"amdihk64.dll", 12, out, sizeof(out));
    CHECK(std::string(out) == "amdihk64.dll");
    NarrowName(L"na\u00ef" L"ve.dll", 9, out, sizeof(out));
    CHECK(std::string(out) == "na?ve.dll");
    // Cut to the buffer, always ended.
    const std::wstring longname(100, L'a');
    NarrowName(longname.c_str(), longname.size(), out, sizeof(out));
    CHECK(std::strlen(out) == sizeof(out) - 1);
    // A length shorter than the string is obeyed (the loader's strings are counted, not ended).
    NarrowName(L"abcdef", 3, out, sizeof(out));
    CHECK(std::string(out) == "abc");
    char tiny[1];
    NarrowName(L"abc", 3, tiny, sizeof(tiny));
    CHECK(tiny[0] == '\0');
    // A name of the longest length survives the ring whole.
    ModuleRing ring;
    ModuleEvent e;
    ring.Record(ModuleEvent::kLoaded, 1, 1, std::string(100, 'z').c_str(), 0, 0);
    CHECK(ring.Read(0, &e) && std::strlen(e.name) == ModuleEvent::kNameBytes - 1);
    ring.Record(ModuleEvent::kLoaded, 1, 1, nullptr, 0, 0);
    CHECK(ring.Read(1, &e) && e.name[0] == '\0');
}

void TestText() {
    ModuleRing ring;
    char text[400];
    DescribeUncovered(ring, 0x7FFE6FDE6E60ull, 9000, text, sizeof(text));
    CHECK(std::strstr(text, "is in no loaded module and no unload") != nullptr);
    CHECK(std::strstr(text, "0 loader events seen") != nullptr);
    ring.Record(ModuleEvent::kUnloaded, 0x7FFE6FDE0000ull, 0x3C000, "amdihk64.dll", 5800, 9);
    DescribeUncovered(ring, 0x7FFE6FDE6E60ull, 9000, text, sizeof(text));
    std::printf("%s\n", text);
    CHECK(std::strstr(text, "0x00007FFE6FDE6E60 is in no loaded module; the module that covered it was unloaded 3.2 ms before this report") != nullptr);
    CHECK(std::strstr(text, "thread 9: amdihk64.dll base 0x00007FFE6FDE0000 size 0x3C000") != nullptr);
    // A clock that went the other way never prints a negative time.
    DescribeUncovered(ring, 0x7FFE6FDE6E60ull, 100, text, sizeof(text));
    CHECK(std::strstr(text, "unloaded 0.0 ms") != nullptr);
}

// Writers on four threads while a reader looks for modules: whatever the reader gets is a whole event of one writer.
void TestThreads() {
    ModuleRing ring;
    std::atomic<bool> stop{false};
    std::vector<std::thread> writers;
    for (uint32_t t = 1; t <= 4; ++t) {
        writers.emplace_back([&ring, &stop, t] {
            const std::string name = "writer" + std::to_string(t) + ".dll";
            for (uint64_t i = 0; !stop.load(); ++i) {
                // base, size and thread all say which writer it is.
                ring.Record(ModuleEvent::kUnloaded, 0x1000000ull * t, 0x1000ull * t, name.c_str(), i, t);
            }
        });
    }
    while (ring.Count() < 1000) std::this_thread::yield();
    int torn = 0;
    int found = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < end) {
        for (uint32_t t = 1; t <= 4; ++t) {
            ModuleEvent e;
            if (ring.FindCovering(0x1000000ull * t + 8, ModuleEvent::kUnloaded, &e)) {
                ++found;
                const std::string want = "writer" + std::to_string(t) + ".dll";
                if (e.thread != t || e.size != 0x1000ull * t || want != e.name) ++torn;
            }
        }
    }
    stop.store(true);
    for (auto& w : writers) w.join();
    CHECK(torn == 0);
    CHECK(found > 0);
    CHECK(ring.Count() >= 1000);
}

// A reader on the slots the writer is about to overwrite (the oldest held ones, where `Read` meets a rewrite in flight) while one writer
// records events whose every field carries the same number. Read may refuse such a slot; whatever it returns must be one whole event.
// FindCovering stops at the newest match, which no writer is rewriting, so it never meets this; this is the test that does.
struct OldestSlotResult {
    long reads = 0;
    long refused = 0;
    long torn = 0;
};

bool WholeEvent(const ModuleEvent& e) {
    const uint64_t v = e.size;
    char want[32];
    std::snprintf(want, sizeof(want), "m%llu", static_cast<unsigned long long>(v));
    return e.kind == ModuleEvent::kUnloaded && e.base == v * 0x10000ull && e.when_us == v &&
           e.thread == static_cast<uint32_t>(v) && std::strcmp(e.name, want) == 0;
}

OldestSlotResult RunOldestSlotReaders(int milliseconds) {
    ModuleRing ring;
    std::atomic<bool> stop{false};
    std::thread writer([&ring, &stop] {
        for (uint64_t v = 1; !stop.load(std::memory_order_relaxed); ++v) {
            char name[32];
            std::snprintf(name, sizeof(name), "m%llu", static_cast<unsigned long long>(v));
            ring.Record(ModuleEvent::kUnloaded, v * 0x10000ull, v, name, v, static_cast<uint32_t>(v));
        }
    });
    while (ring.Count() < 2 * ModuleRing::kSlots) std::this_thread::yield();
    std::atomic<long> reads{0}, refused{0}, torn{0};
    std::vector<std::thread> readers;
    for (int r = 0; r < 2; ++r) {
        readers.emplace_back([&] {
            long my_reads = 0, my_refused = 0, my_torn = 0;
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
            while (std::chrono::steady_clock::now() < end) {
                for (int pass = 0; pass < 256; ++pass) {
                    const uint64_t count = ring.Count();
                    for (uint64_t k = 0; k < 4; ++k) {
                        ModuleEvent e;
                        if (!ring.Read(count - ModuleRing::kSlots + k, &e)) {
                            ++my_refused;
                        } else {
                            ++my_reads;
                            if (!WholeEvent(e)) ++my_torn;
                        }
                    }
                }
            }
            reads += my_reads;
            refused += my_refused;
            torn += my_torn;
        });
    }
    for (auto& t : readers) t.join();
    stop.store(true);
    writer.join();
    return {reads.load(), refused.load(), torn.load()};
}

void TestOldestSlotUnderRewrite() {
    const OldestSlotResult r = RunOldestSlotReaders(400);
    std::printf("oldest-slot readers: %ld whole events read, %ld refused, %ld torn\n", r.reads, r.refused, r.torn);
    CHECK(r.torn == 0);
    CHECK(r.reads > 1000);   // the readers did read
    CHECK(r.refused > 0);    // and did meet a slot that was rewritten under them (otherwise the test saw nothing of the race)
}

}  // namespace

int main() {
    TestCovering();
    TestNewestWins();
    TestWrap();
    TestNames();
    TestText();
    TestThreads();
    TestOldestSlotUnderRewrite();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
