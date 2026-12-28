// Finds physics values that were changed in memory behind the game's back, and puts them back (used by stock_physics.cpp).
//
// A copy of a loaded physics file is kept outside of the game's memory, taken when it is loaded. The game does not write to
// the file after that, so a value that differs was written by something else. There are no limits and no guesses:
// a value is either the one that was put there or it is not.
//
// No game code in here: stock_physics_rules_test.cpp runs it on made up files and on the real ones.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "stock_physics_rules.h"

namespace larecomp::stock_physics {

// Calls visit(Place, name) for every value of a file, with the filled in ones and the upgrade table. `counts` says how
// many upgrade records there are of each kind.
using UpgradeCounts = std::array<uint16_t, std::size(kUpgrades)>;
template <class Visit>
void ForEachFileValue(const UpgradeCounts& counts, Visit&& visit) {
    ForEachValue(visit);
    for (int sim = 0; sim < 2; ++sim)
        for (int i = 0; i < 6; ++i) visit(FilledPlace(sim, i), kFilled[i / 3].name);
    for (size_t kind = 0; kind < counts.size(); ++kind) {
        visit(UpgradeCountPlace(kUpgrades[kind]), "upgrade count");
        for (uint32_t at = 0; at < uint32_t{counts[kind]} * kUpgrades[kind].record; at += 2)
            visit(Place{kUpgradeTable, kUpgrades[kind].slot, static_cast<uint16_t>(at), 2}, "upgrade levels");
    }
}

class Snapshot {
public:
    explicit operator bool() const { return !words_.empty(); }
    void Clear() { words_.clear(); }

    template <class Image>
    void TakeFile(const Image& image, uint32_t type) {
        for (size_t kind = 0; kind < counts_.size(); ++kind) {
            const uint32_t count = UpgradeCount(image, type, kUpgrades[kind]);
            counts_[kind] = static_cast<uint16_t>(count <= kMaxUpgradeRecords ? count : 0);
        }
        Take(image, type, [this](auto&& visit) { ForEachFileValue(counts_, visit); });
    }

    // Puts back what differs, and calls changed(name, place, found, kept) for each. Returns how many there were. With
    // `write` off it only looks.
    template <class Image, class Changed>
    uint32_t RestoreFile(const Image& image, uint32_t type, bool write, Changed&& changed) const {
        return Restore(image, type, write, changed, [this](auto&& visit) { ForEachFileValue(counts_, visit); });
    }

private:
    static constexpr uint64_t kAbsent = ~uint64_t{0};

    template <class Image, class ForEach>
    void Take(const Image& image, uint32_t object, ForEach&& for_each) {
        words_.clear();
        for_each([&](const Place& place, const char*) {
            const uint8_t* from = Follow(image, object, place);
            words_.push_back(from ? Load(from, place.size) : kAbsent);
        });
    }
    template <class Image, class Changed, class ForEach>
    uint32_t Restore(const Image& image, uint32_t object, bool write, Changed& changed, ForEach&& for_each) const {
        if (words_.empty()) return 0;
        uint32_t count = 0;
        size_t next = 0;
        for_each([&](const Place& place, const char* name) {
            const uint64_t kept = words_[next++];
            if (kept == kAbsent) return;
            uint8_t* at = Follow(image, object, place);
            if (!at) return;
            const uint32_t found = Load(at, place.size);
            if (found == kept) return;
            ++count;
            changed(name, place, found, static_cast<uint32_t>(kept));
            if (write) Store(at, place.size, static_cast<uint32_t>(kept));
        });
        return count;
    }

    std::vector<uint64_t> words_;
    UpgradeCounts counts_{};
};

}  // namespace larecomp::stock_physics
