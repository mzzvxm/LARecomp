#pragma once

// The game's table of open files. It keeps one slot for every file of every car it knows from the
// start on, and its own files leave too little room in 17,000 slots for many car mods: with the table
// full a file the game needs does not open and the start crashes. Free of game types, for a host test.

#include <atomic>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "mod_rules.h"

namespace mc::modloader {

constexpr uint32_t kStockStreamSlots = 17000;
// The last handle number of the next power of two is left unused, so that no handle can come out as -1,
// the game's value for a failed open.
constexpr uint32_t kModStreamSlots = 32767;
// What mods may add: the game's own files fit in the table it asks for.
constexpr uint32_t kModStreamBudget = kModStreamSlots - kStockStreamSlots;

constexpr uint32_t StreamCapacity(uint32_t requested, bool mods) {
    return mods && requested == kStockStreamSlots ? kModStreamSlots : requested;
}

// Set once the mods' archive is going to be mounted.
inline std::atomic<bool> g_mods_add_files{false};

struct ModNameLess {
    bool operator()(const std::string& a, const std::string& b) const { return rules::NameLess(a, b); }
};
// For each mod folder, the files it would add that the game does not ship: a key that names the file
// (or the car or wheel built from a model) and the slots it takes.
using ModStreamCosts = std::map<std::string, std::vector<std::pair<std::string, uint32_t>>, ModNameLess>;

// The mods to leave out so that the rest fit in `budget`: whole mods, from the end of the name order.
// A key two mods share counts once; a mod that adds nothing is never left out.
inline std::set<std::string> ModsBeyondStreamBudget(const ModStreamCosts& mods, uint32_t budget) {
    std::set<std::string> left_out;
    std::set<std::string> counted;
    uint64_t used = 0;
    bool full = false;
    for (const auto& [mod, files] : mods) {
        std::set<std::string> fresh;
        uint64_t cost = 0;
        for (const auto& [key, slots] : files)
            if (!counted.contains(key) && fresh.insert(key).second) cost += slots;
        if (cost == 0) continue;
        // A mod that would not fit even alone is left out by itself: the ones after it still get their turn.
        if (cost > budget) {
            left_out.insert(mod);
            continue;
        }
        if (full || cost > budget - used) {
            full = true;
            left_out.insert(mod);
            continue;
        }
        used += cost;
        counted.merge(fresh);
    }
    return left_out;
}

}  // namespace mc::modloader
