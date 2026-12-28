#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>

#include "memory_line.h"

namespace larecomp::archive {

std::filesystem::path GameArchive();

// A read may span several retries. Keep the background reader out of the way until
// the last foreground reader returns, including reads from other archives.
inline std::atomic<unsigned> readers{0};
struct ForegroundRead {
    ForegroundRead() { readers.fetch_add(1, std::memory_order_relaxed); }
    ~ForegroundRead() { readers.fetch_sub(1, std::memory_order_relaxed); }
    ForegroundRead(const ForegroundRead&) = delete;
};

inline bool HasRoom(const memline::Reading& memory, uint64_t bytes) {
    // Leave space for the rise from boot to the loaded city, even after the
    // entire file becomes resident. A container may have less than the host.
    constexpr uint64_t reserve = 2ull << 30;
    uint64_t free = memory.ram_available.value_or(0);
    if (memory.group_limit) {
        if (!memory.group_used || *memory.group_used >= *memory.group_limit) return false;
        free = std::min(free, *memory.group_limit - *memory.group_used);
    }
    return free >= reserve && free - reserve >= bytes;
}

// Read sequentially through the normal file cache. Check memory again every
// 16 MiB and yield between blocks. An interrupted read never affects mounting.
inline constexpr unsigned kBlock = 256 * 1024;
template<class Memory, class Stop, class Pause, class Read>
void Warm(bool seek_penalty, uint64_t size, Memory memory, Stop stop, Pause pause, Read read) {
    if (!seek_penalty) return;
    for (uint64_t offset = 0; offset < size;) {
        if (stop()) return;
        if (readers.load(std::memory_order_relaxed)) {
            pause();
            continue;
        }
        if (offset % (16u << 20) == 0 && !HasRoom(memory(), size - offset)) return;
        const auto count = static_cast<unsigned>(std::min<uint64_t>(kBlock, size - offset));
        if (!read(count)) return;
        offset += count;
    }
}

}  // namespace larecomp::archive
