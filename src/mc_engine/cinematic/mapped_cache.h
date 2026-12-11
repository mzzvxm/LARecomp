#pragma once

#include <cstdint>
#include <unordered_map>

namespace mc::cinematic::mapping {

enum class Probe { readable, unreadable, denied };

// A cache belongs to one state-log row. Probes return denied only when Linux
// cannot use process_vm_readv, so the original plausible-address fallback applies.
class RowCache {
public:
    template <typename F>
    bool Mapped(uint32_t ea, uint32_t len, F&& probe) {
        const uint64_t end = uint64_t(ea) + len;
        if (ea < 0x10000 || len == 0 || end > 0x100000000ull) return false;
        for (uint64_t page = uint64_t(ea) & ~uint64_t(0xfff); page < end; page += 0x1000) {
            const auto key = static_cast<uint32_t>(page);
            auto it = pages_.find(key);
            if (it == pages_.end()) {
                const Probe verdict = probe(key);
                if (verdict == Probe::denied) return ea < 0xC0000000u;
                it = pages_.emplace(key, verdict == Probe::readable).first;
            }
            if (!it->second) return false;
        }
        return true;
    }
private:
    std::unordered_map<uint32_t, bool> pages_;
};

template <typename F>
bool WholeWheel(uint32_t wheel, uint32_t first, uint32_t last, F&& mapped) {
    const uint64_t start = uint64_t(wheel) + first;
    const uint64_t end = uint64_t(wheel) + last + 4;
    // When Linux denies the probe, its fallback depends on the field address.
    // A range crossing that boundary must keep the individual checks.
    return end <= 0x100000000ull && !(start < 0xC0000000ull && end > 0xC0000000ull) &&
           mapped(static_cast<uint32_t>(start), last + 4 - first);
}

template <typename F>
bool WheelField(bool whole, uint32_t address, uint32_t length, F&& mapped) {
    return whole || mapped(address, length);
}

inline thread_local RowCache* current = nullptr;

class ScopedRow {
public:
    ScopedRow() : previous_(current) { current = &cache_; }
    ~ScopedRow() { current = previous_; }
    ScopedRow(const ScopedRow&) = delete;
    ScopedRow& operator=(const ScopedRow&) = delete;
private:
    RowCache cache_;
    RowCache* previous_;
};

}  // namespace mc::cinematic::mapping
