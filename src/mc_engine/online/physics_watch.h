// Finds physics values that were changed in memory behind the game's back, and puts them back (used by stock_physics.cpp).
//
// Two copies are kept outside of the game's memory: one of a loaded physics file, taken when it is loaded, and one of the
// values the car being driven runs on, taken each time the game has worked them out of the file. Between those moments the
// game does not touch these values, so one that differs was written by something else. There are no limits and no guesses:
// a value is either the one that was put there or it is not.
//
// No game code in here: stock_physics_rules_test.cpp runs it on made up files and on the real ones.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "stock_physics_rules.h"

namespace larecomp::stock_physics {

// The live car has the objects of a file at slots of its own.
inline constexpr uint16_t kLiveInput = 88;
inline constexpr uint16_t kLiveSim = 92;
inline constexpr uint16_t kLiveGyro = 96;

// Values of the live car that the game itself changes after it worked them out:
//   Mass          sub_8232B150 adds to it for as long as an ability lasts
//   CenterOfMass  sub_82363210 fits it to the ride height
//   wheels        sub_8236BC20 takes radius, width and suspension offset from the car's config; sub_82336128 writes the
//                 steering limit every frame; sub_823454E8 has suspension values of its own for cars with hydraulics
// What the game reads of them comes from the file or the config, and those are looked after.
inline bool GameMovesLive(const Place& place) {
    if (place.first != kLiveSim) return false;
    if (place.second == 0) return place.at == 112 || (place.at >= 48 && place.at < 60);
    if (place.second != 136 && place.second != 140) return false;
    for (const uint16_t at : {4, 8, 40, 76, 80, 88, 92, 100})
        if (place.at == at) return true;
    return false;
}

// When the game drives the car itself, as on the way out of a garage, sub_822B97E0 and sub_82745370 have the clutch engage
// at idle, and sub_82744988 gives it its own value back. That one value is right too.
inline constexpr Place kLiveIdleRpm{kLiveSim, 144, 8, 4};
inline constexpr Place kLiveEngageRpm{kLiveSim, 144, 20, 4};
template <class Image>
bool GameDrives(const Image& image, uint32_t car, const Place& place, uint32_t found) {
    if (!(place == kLiveEngageRpm)) return false;
    const uint8_t* idle = Follow(image, car, kLiveIdleRpm);
    return idle && Load(idle, 4) == found;
}

// Calls visit(Place, name) for the values of a live car that only change when the game works them out again.
template <class Visit>
void ForEachLiveValue(Visit&& visit) {
    const auto object = [&](uint16_t first, uint16_t second, std::span<const Field> fields) {
        for (const Field& field : fields)
            for (uint16_t i = 0; i < field.count; ++i) {
                const Place place{first, second, static_cast<uint16_t>(field.at + i * field.size), field.size};
                if (!GameMovesLive(place)) visit(place, field.name);
            }
    };
    object(kLiveInput, 0, kInput);
    object(kLiveSim, 0, kSim);
    for (const Part& part : kSimParts) object(kLiveSim, part.slot, part.fields);
    object(kLiveGyro, 0, kGyro);
}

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
    template <class Image>
    void TakeLive(const Image& image, uint32_t car) {
        Take(image, car, [](auto&& visit) { ForEachLiveValue(visit); });
    }

    // Puts back what differs, and calls changed(name, place, found, kept) for each. Returns how many there were. With
    // `write` off it only looks.
    template <class Image, class Changed>
    uint32_t RestoreFile(const Image& image, uint32_t type, bool write, Changed&& changed) const {
        return Restore(image, type, write, changed, [this](auto&& visit) { ForEachFileValue(counts_, visit); },
                       [](const Place&, uint32_t) { return false; });
    }
    template <class Image, class Changed>
    uint32_t RestoreLive(const Image& image, uint32_t car, bool write, Changed&& changed) const {
        return Restore(image, car, write, changed, [](auto&& visit) { ForEachLiveValue(visit); },
                       [&](const Place& place, uint32_t found) { return GameDrives(image, car, place, found); });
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
    template <class Image, class Changed, class ForEach, class Allowed>
    uint32_t Restore(const Image& image, uint32_t object, bool write, Changed& changed, ForEach&& for_each,
                     Allowed&& allowed) const {
        if (words_.empty()) return 0;
        uint32_t count = 0;
        size_t next = 0;
        for_each([&](const Place& place, const char* name) {
            const uint64_t kept = words_[next++];
            if (kept == kAbsent) return;
            uint8_t* at = Follow(image, object, place);
            if (!at) return;
            const uint32_t found = Load(at, place.size);
            if (found == kept || allowed(place, found)) return;
            ++count;
            changed(name, place, found, static_cast<uint32_t>(kept));
            if (write) Store(at, place.size, static_cast<uint32_t>(kept));
        });
        return count;
    }

    std::vector<uint64_t> words_;
    UpgradeCounts counts_{};
};

// The nitro of the car being driven: how many are left, how much of the running one is left, and whether one is running.
// The game spends them all the time, but gives more in few places, all known. So less than before is always right, and more
// is right only when one of those places gave it.
struct Nitro {
    int32_t count = 0;    // left
    int32_t refill = 0;   // what a refill goes up to
    float boost = 0.0f;   // of the running one, 1 to 0
    bool running = false;
    bool operator==(const Nitro&) const = default;
};

class NitroWatch {
public:
    // `object` is the guest address of what is looked after, 0 for nothing. `start` is how many the car's physics give it.
    // How the nitro got to be what it is when this begins is not known, so it gets no more than that.
    void Begin(uint32_t object, const Nitro& now, int32_t start) {
        object_ = object;
        kept_ = now;
        kept_.count = std::min(now.count, start);
    }
    void Clear() { object_ = 0; }
    uint32_t object() const { return object_; }

    // What the nitro has to be, with `now` in memory. Takes over what the game spent.
    Nitro Settle(const Nitro& now, int32_t start) {
        kept_.count = std::min(kept_.count, now.count);
        kept_.refill = std::min(now.refill, start);
        kept_.boost = now.boost <= kept_.boost ? now.boost : kept_.boost;  // a NaN is not less
        kept_.running = kept_.running && now.running;
        return kept_;
    }
    // One of the places that give nitro was just gone through.
    void Given(const Nitro& now) { kept_ = now; }

private:
    uint32_t object_ = 0;
    Nitro kept_;
};

}  // namespace larecomp::stock_physics
