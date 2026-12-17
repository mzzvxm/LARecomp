#pragma once
//
// A short history of the DLLs the process loaded and unloaded, for the crash report.
//
// A thread that starts in code that has been unloaded (a driver's helper DLL that left while a timer or a
// thread it made was still pending) faults at an address no loaded module covers, and the report could say
// nothing but "?+0x...". With this ring, written by the loader's DLL notification (crash_handler.cpp), the
// report names the module that covered the address last, when it left and on which thread.
//
// The writer runs inside the loader lock, so it takes no lock, allocates nothing and logs nothing. Every
// field of a slot is an atomic word and a slot is only believed when its stamp is the same before and after
// it was read, so the crash handler can read the ring while other threads still write it. The file needs
// nothing of Windows and is checked by crash_module_ring_test.cpp.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace larecomp::crash {

struct ModuleEvent {
    enum Kind : uint8_t { kLoaded = 1, kUnloaded = 2 };
    static constexpr size_t kNameWords = 5;
    static constexpr size_t kNameBytes = kNameWords * 8;  // 39 characters and the end

    uint64_t base = 0;
    uint64_t size = 0;
    uint64_t when_us = 0;  // microseconds on any steady clock; only the differences are read
    uint32_t thread = 0;
    uint8_t kind = 0;
    char name[kNameBytes] = {};  // the file name without the folder, ASCII
};

// The name of a module, as the loader gives it (UTF-16), cut to `cap` bytes with the end; a character
// outside ASCII becomes '?'.
inline void NarrowName(const wchar_t* wide, size_t length, char* out, size_t cap) {
    if (cap == 0) return;
    size_t n = 0;
    for (; wide && n < length && n + 1 < cap && wide[n]; ++n) {
        out[n] = wide[n] >= 0x20 && wide[n] < 0x7f ? static_cast<char>(wide[n]) : '?';
    }
    out[n] = '\0';
}

class ModuleRing {
public:
    static constexpr size_t kSlots = 256;
    static constexpr uint64_t kBusy = ~uint64_t{0};

    // Safe from any thread, from inside the loader lock.
    void Record(uint8_t kind, uint64_t base, uint64_t size, const char* name, uint64_t when_us,
                uint32_t thread) {
        const uint64_t index = next_.fetch_add(1, std::memory_order_relaxed);
        Slot& slot = slots_[index % kSlots];
        // Take the slot: kBusy means "being written". A writer that finds it taken (another was preempted for a whole turn
        // of the ring) drops its event rather than mix two events in one slot; the readers skip the hole.
        uint64_t seen = slot.stamp.load(std::memory_order_relaxed);
        if (seen == kBusy || !slot.stamp.compare_exchange_strong(seen, kBusy, std::memory_order_acquire)) return;
        std::atomic_thread_fence(std::memory_order_release);
        slot.base.store(base, std::memory_order_relaxed);
        slot.size.store(size, std::memory_order_relaxed);
        slot.when_us.store(when_us, std::memory_order_relaxed);
        slot.kind_thread.store((static_cast<uint64_t>(kind) << 32) | thread, std::memory_order_relaxed);
        char text[ModuleEvent::kNameBytes] = {};
        for (size_t i = 0; name && name[i] && i + 1 < sizeof(text); ++i) text[i] = name[i];
        for (size_t w = 0; w < ModuleEvent::kNameWords; ++w) {
            uint64_t word;
            std::memcpy(&word, text + w * 8, 8);
            slot.name[w].store(word, std::memory_order_relaxed);
        }
        slot.stamp.store(index + 1, std::memory_order_release);  // "event number `index` is whole"
    }

    // How many events were recorded since the start; the ones held are the newest kSlots of them.
    uint64_t Count() const { return next_.load(std::memory_order_acquire); }

    // Event number `index` (0 is the first ever recorded). False when it was overwritten or is not whole yet.
    bool Read(uint64_t index, ModuleEvent* out) const {
        const Slot& slot = slots_[index % kSlots];
        if (slot.stamp.load(std::memory_order_acquire) != index + 1) return false;
        ModuleEvent e;
        e.base = slot.base.load(std::memory_order_relaxed);
        e.size = slot.size.load(std::memory_order_relaxed);
        e.when_us = slot.when_us.load(std::memory_order_relaxed);
        const uint64_t kt = slot.kind_thread.load(std::memory_order_relaxed);
        e.kind = static_cast<uint8_t>(kt >> 32);
        e.thread = static_cast<uint32_t>(kt);
        for (size_t w = 0; w < ModuleEvent::kNameWords; ++w) {
            const uint64_t word = slot.name[w].load(std::memory_order_relaxed);
            std::memcpy(e.name + w * 8, &word, 8);
        }
        e.name[ModuleEvent::kNameBytes - 1] = '\0';
        std::atomic_thread_fence(std::memory_order_acquire);
        if (slot.stamp.load(std::memory_order_relaxed) != index + 1) return false;  // rewritten meanwhile
        *out = e;
        return true;
    }

    // The newest held event of `kind` whose range [base, base + size) holds `address`.
    bool FindCovering(uint64_t address, uint8_t kind, ModuleEvent* out) const {
        const uint64_t count = Count();
        const uint64_t oldest = count > kSlots ? count - kSlots : 0;
        for (uint64_t index = count; index-- > oldest;) {
            ModuleEvent e;
            if (!Read(index, &e) || e.kind != kind) continue;
            if (address >= e.base && address - e.base < e.size) {
                *out = e;
                return true;
            }
        }
        return false;
    }

private:
    struct Slot {
        std::atomic<uint64_t> stamp{0};  // event number + 1 once the slot is whole; 0 never written, kBusy being written
        std::atomic<uint64_t> base{0};
        std::atomic<uint64_t> size{0};
        std::atomic<uint64_t> when_us{0};
        std::atomic<uint64_t> kind_thread{0};
        std::atomic<uint64_t> name[ModuleEvent::kNameWords] = {};
    };

    std::atomic<uint64_t> next_{0};
    Slot slots_[kSlots];
};

// One line for the log: "unloaded 3.2 ms before this report by thread 4172: amdihk64.dll 0x... + 0x3C000".
inline void FormatModuleEvent(const ModuleEvent& e, uint64_t now_us, char* out, size_t cap) {
    const double ms = now_us >= e.when_us ? static_cast<double>(now_us - e.when_us) / 1000.0 : 0.0;
    std::snprintf(out, cap, "%s %.1f ms before this report, thread %u: %s base 0x%016llX size 0x%llX",
                  e.kind == ModuleEvent::kUnloaded ? "unloaded" : "loaded", ms, e.thread, e.name,
                  static_cast<unsigned long long>(e.base), static_cast<unsigned long long>(e.size));
}

// What to say about `address` when no loaded module covers it (the caller checked): the module that covered it
// and left, else that nothing the ring saw did.
inline void DescribeUncovered(const ModuleRing& ring, uint64_t address, uint64_t now_us, char* out,
                              size_t cap) {
    ModuleEvent e;
    if (ring.FindCovering(address, ModuleEvent::kUnloaded, &e)) {
        char line[200];
        FormatModuleEvent(e, now_us, line, sizeof(line));
        std::snprintf(out, cap, "0x%016llX is in no loaded module; the module that covered it was %s",
                      static_cast<unsigned long long>(address), line);
    } else {
        std::snprintf(out, cap,
                      "0x%016llX is in no loaded module and no unload the logger saw covered it (%llu loader "
                      "events seen since it started, %zu held)",
                      static_cast<unsigned long long>(address),
                      static_cast<unsigned long long>(ring.Count()),
                      static_cast<size_t>(ring.Count() < ModuleRing::kSlots ? ring.Count() : ModuleRing::kSlots));
    }
}

}  // namespace larecomp::crash
