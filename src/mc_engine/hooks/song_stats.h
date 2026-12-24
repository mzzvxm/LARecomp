#pragma once
// The saved list of player stats, and the entries in it that count songs.
//
// The "Stats" block of mc4.sav is 16908 bytes: a 904-byte header, the number of
// entries (big-endian u32 at +904) and room for 1000 entries of 16 bytes at +908.
// An entry starts with a 4-character tag and a sub id. The game keeps the entries
// sorted by those 8 bytes and finds one with a binary search.
//
// Nothing here needs the game: song_stats_test.cpp checks it.

#include <cstdint>
#include <cstring>

namespace larecomp::song_stats {

inline constexpr uint32_t kCountOffset = 904;
inline constexpr uint32_t kEntriesOffset = 908;
inline constexpr uint32_t kEntrySize = 16;
inline constexpr uint32_t kMaxEntries = 1000;
inline constexpr uint32_t kBlockSize = kEntriesOffset + kMaxEntries * kEntrySize;

// 'tMTP': how many times one song was announced, sub id = station * 256 + song.
inline constexpr uint32_t kSongTag = 0x744D5450u;

inline uint32_t ReadBe32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

inline void WriteBe32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v >> 24);
    p[1] = uint8_t(v >> 16);
    p[2] = uint8_t(v >> 8);
    p[3] = uint8_t(v);
}

// Takes the song entries out of a saved block and returns how many there were. The
// others keep their order, and the freed room at the end is cleared like the game's
// own unused entries. A block with an impossible count is left alone.
inline uint32_t DropSongEntries(uint8_t* block, uint32_t size) {
    if (!block || size < kBlockSize) return 0;
    const uint32_t count = ReadBe32(block + kCountOffset);
    if (count > kMaxEntries) return 0;
    uint8_t* const entries = block + kEntriesOffset;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* entry = entries + i * kEntrySize;
        if (ReadBe32(entry) == kSongTag) continue;
        if (kept != i) std::memcpy(entries + kept * kEntrySize, entry, kEntrySize);
        ++kept;
    }
    if (kept == count) return 0;
    std::memset(entries + kept * kEntrySize, 0, size_t(count - kept) * kEntrySize);
    WriteBe32(block + kCountOffset, kept);
    return count - kept;
}

}  // namespace larecomp::song_stats
