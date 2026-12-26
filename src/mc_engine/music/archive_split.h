// Which music archive each custom song's bank goes into.
//
// The game opens no file that starts 2 GiB or further into an archive: the top
// bit of an entry's offset word is the one that marks a directory. A bank past
// that point is listed on the radio and plays nothing. So every archive is kept
// within 2 GiB, header and padding included, and a song that fits in none of
// them is left off the radio.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace mc::music {

constexpr uint64_t kArchiveEndLimit = 0x80000000ull;
// Room for the archive's header and table of contents: far more than the few
// thousand entries a radio can hold take up.
constexpr uint64_t kArchiveHeaderReserve = 1ull << 20;
constexpr uint64_t kArchivePayloadLimit = kArchiveEndLimit - kArchiveHeaderReserve;
constexpr size_t kArchiveCap = 4;

// Fills one archive after another, in the order the banks are offered. The
// radio's song list and the archive packer both go through this, so a listed
// song is a packed one.
class ArchiveSplit {
public:
    // The archive a bank of `size` bytes would go into, or -1 if there is no
    // room left for it. Changes nothing.
    int Fit(uint64_t size) const {
        if (size > kArchivePayloadLimit) return -1;
        if (used_[current_] + Padded(size) <= kArchivePayloadLimit)
            return static_cast<int>(current_);
        return current_ + 1 < kArchiveCap ? static_cast<int>(current_ + 1) : -1;
    }

    // Records the bank in the archive Fit named for it.
    void Take(int archive, uint64_t size) {
        current_ = static_cast<size_t>(archive);
        used_[current_] += Padded(size);
    }

    uint64_t Used(size_t archive) const { return used_[archive]; }

private:
    static uint64_t Padded(uint64_t size) { return (size + 2047ull) & ~2047ull; }

    std::array<uint64_t, kArchiveCap> used_{};
    size_t current_ = 0;
};

}  // namespace mc::music
