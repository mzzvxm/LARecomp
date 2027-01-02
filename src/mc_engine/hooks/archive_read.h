#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>

#include "memory_line.h"

namespace larecomp::archive {

std::filesystem::path GameArchive();
bool Direct();
bool Loaded();
void StopReadAhead();
#ifdef LARECOMP_ARCHIVE_TEST
bool TestDisk();
void TestBlock(const char* bytes, unsigned count);
#endif

using Clock = std::chrono::steady_clock;
inline std::atomic<Clock::duration::rep> last_read{0};

// A read may span several retries. Keep the background reader out of the way until
// the last foreground reader returns, including reads from other archives.
alignas(64) inline std::atomic<unsigned> readers{0};
struct ForegroundRead {
    ForegroundRead() { ++readers; }
    ~ForegroundRead() {
        last_read.store(Clock::now().time_since_epoch().count());
        --readers;
    }
    ForegroundRead(const ForegroundRead&) = delete;
};

inline bool HasRoom(const memline::Reading& memory, uint64_t bytes) {
    // Leave space for the rise from boot to the loaded city, even after the
    // entire file becomes resident. A container may have less than the host.
    constexpr uint64_t reserve = 2ull << 30;
    uint64_t free = memory.ram_available.value_or(0);
    if (memory.group_limit) {
        free = std::min(free, memory.group_available.value_or(0));
    }
    return free >= reserve && free - reserve >= bytes;
}

inline bool Quiet(Clock::time_point now) {
    return !readers.load() && now - Clock::time_point(Clock::duration(last_read.load())) >= std::chrono::milliseconds(500);
}

// Read sequentially through the normal file cache. Check memory again every
// 16 MiB and yield between blocks. An interrupted read never affects mounting.
inline constexpr unsigned kBlock = 256 * 1024;
template<class Memory, class Stop, class Pause, class Read>
void Warm(bool seek_penalty, uint64_t size, Memory memory, Stop stop, Pause pause, Read read) {
    if (!seek_penalty) return;
    for (uint64_t offset = 0; offset < size;) {
        if (stop()) return;
        if (!Quiet(Clock::now())) {
            pause();
            continue;
        }
        if (offset % (16u << 20) == 0 && !HasRoom(memory(), size)) return;
        const auto count = static_cast<unsigned>(std::min<uint64_t>(kBlock, size - offset));
        if (stop()) return;
        if (!Quiet(Clock::now())) { pause(); continue; }
        if (!read(count)) return;
        offset += count;
    }
}

}  // namespace larecomp::archive
