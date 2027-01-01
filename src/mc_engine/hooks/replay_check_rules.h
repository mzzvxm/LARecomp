#pragma once
//
// What a race's updates looked like, kept to say where a replay of it first went another way
// (hooks/replay_check.cpp). Pure: replay_check_test.cpp compiles it alone.
//
// An update is kept in 20 bytes and 4 per car (a car's slot and 24 bits of a hash of its
// position): about 2 MB for ten minutes at 60 FPS with 8 cars, 16 MB at the cap.
//
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace mc::replay_check {

struct Car {
    uint32_t slot = 0;
    uint32_t pos[3] = {};  // the floats' bits, as the game compares them
};

// The state at the start of one update. step, scale and race_ms are what the update before it left.
struct Update {
    uint32_t step = 0;    // float bits
    uint32_t scale = 0;   // float bits
    int32_t race_ms = 0;  // the race clock
    bool quick_steer = false;  // the steering took the keyboard's quick rate in this update
    uint8_t bit = 0;           // the game's bit from the positions, the one it records
    std::vector<Car> cars;
    bool corrected_handling = false;
};

inline float Float(uint32_t bits) {
    float f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

// A car's slot (the list holds 100 at most) and a hash of its position, in one word.
inline uint32_t Packed(const Car& car) {
    uint32_t h = 2166136261u;
    for (const uint32_t word : car.pos) h = (h ^ word) * 16777619u;
    return (car.slot << 24) | ((h ^ (h >> 24)) & 0x00FFFFFFu);
}

// Before a warp's camera flight, the warper (sub_8221BE98, states 21 to 26) waits until its own timer has 0.1 s. When a race or a replay
// starts, the timer already holds the step of an update that is not recorded, and whatever that step was moves the flight to another
// recorded update: the countdown then starts elsewhere and the replay ends. The timer is therefore started again with the recording, so
// that only recorded updates count. Returns what the timer holds from then on.
inline float WarpTimerAtStart(uint32_t warper_state, float timer) {
    return warper_state >= 21 && warper_state <= 26 ? 0.0f : timer;
}

// The city's free-roam racers are taken off the road when a race starts, and a flag on each one says it was taken. The start of a
// recording and of its replay both put the cars where they were before that and then take the racers off again, but the game skips a
// racer that still has the flag. In a replay it still has it from the race, so a racer that was free when the race started would stay
// on the road; and a racer that was already off when the race started must not be taken a second time, because it has since settled
// where it was sent. Either one ends the replay in its first update. So the flags the race's start found are kept with the race, and
// its replay's start gets them back. A replay loaded in another session has none and is left as the game does it.
//
// `manager` is the game's racer manager. Only the racers in its list that are of the kind a race takes are read or written.
constexpr uint32_t kRacerList = 4, kRacerListSize = 8, kRacerKind = 872, kRacerTaken = 880, kRacerTakenKind = 1;

class TakenRacers {
public:
    // At the start of a recording, before the game takes the racers.
    template <class Word, class Byte>
    void Read(uint32_t manager, Word word, Byte byte) {
        found_.clear();
        ForEach(manager, word, byte, [&](uint32_t racer) { found_.push_back({racer, byte(racer + kRacerTaken)}); });
    }
    // At the recording's first update. A start that records nothing (the game also makes one on the way to showing a replay)
    // leaves the race's flags alone.
    void Keep() { kept_ = found_; }
    // At the start of a replay, before the game takes the racers.
    template <class Word, class Byte, class SetByte>
    void Restore(uint32_t manager, Word word, Byte byte, SetByte set_byte) const {
        ForEach(manager, word, byte, [&](uint32_t racer) {
            for (const Flag& flag : kept_)
                if (flag.racer == racer) set_byte(racer + kRacerTaken, flag.taken);
        });
    }

private:
    struct Flag {
        uint32_t racer;
        uint8_t taken;
    };
    template <class Word, class Byte, class Fn>
    static void ForEach(uint32_t manager, Word word, Byte byte, Fn fn) {
        if (!manager) return;
        const uint32_t list = word(manager + kRacerList);
        const uint32_t size = word(manager + kRacerListSize) >> 16;
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t racer = word(list + 4 * i);
            if (racer && byte(racer + kRacerKind) == kRacerTakenKind) fn(racer);
        }
    }
    std::vector<Flag> found_, kept_;
};

// The first differences between a race and its replay, one for the cars and one for the time.
struct Differences {
    std::optional<std::string> cars;
    std::optional<std::string> time;
    std::optional<uint32_t> car_slot;  // the car that was elsewhere, when that is the car difference
};

class Record {
public:
    // Longer than 80 minutes of race at 60 FPS; a longer one is checked up to here.
    static constexpr size_t kMaxUpdates = 300000;

    void Clear() {
        updates_.clear();
        cars_.clear();
        last_kept_ = false;
        Restart();
    }
    // The replay starts from the beginning.
    void Restart() {
        next_ = 0;
        other_ = false;
        found_ = {};
    }
    void Add(const Update& update) {
        last_kept_ = updates_.size() < kMaxUpdates;
        if (!last_kept_) return;
        updates_.push_back({update.step, update.scale, update.race_ms, static_cast<uint32_t>(cars_.size()),
                            static_cast<uint8_t>(update.cars.size()), update.quick_steer, update.bit, update.corrected_handling});
        for (const Car& car : update.cars) cars_.push_back(Packed(car));
    }
    // `recorded_bit` is the bit the replay itself holds for this update. When it is not the one
    // kept here, the replay is of another race (a saved one, loaded from the menu).
    void Compare(const Update& now, uint8_t recorded_bit) {
        const size_t i = next_++;
        if (i >= updates_.size()) return;
        if (recorded_bit != updates_[i].bit) other_ = true;
        if (other_) return;
        const Kept& then = updates_[i];
        // The first two updates still hold what was there before the race or the replay started.
        if (!found_.time && i >= 2) {
            const std::string at = "update " + std::to_string(i) + ": ";
            if (then.step != now.step) found_.time = at + "the step was " + std::to_string(Float(then.step)) + " s, now " + std::to_string(Float(now.step)) + " s";
            else if (then.scale != now.scale) found_.time = at + "the time scale was " + std::to_string(Float(then.scale)) + ", now " + std::to_string(Float(now.scale));
            else if (then.race_ms != now.race_ms) found_.time = at + "the race clock was " + std::to_string(then.race_ms) + " ms, now " + std::to_string(now.race_ms) + " ms";
        }
        if (!found_.cars) found_.cars = CarDifference(i, then, now);
    }

    // The bit of the update being recorded, known after the positions have been read.
    void SetBit(uint8_t bit) {
        if (last_kept_) updates_.back().bit = bit;
    }
    // Marks the update being recorded.
    void NoteQuickSteer() {
        if (last_kept_) updates_.back().quick_steer = true;
    }
    // Whether the update the replay is in took the quick rate.
    bool QuickSteer() const { return !other_ && next_ > 0 && next_ <= updates_.size() && updates_[next_ - 1].quick_steer; }
    bool CorrectedHandling() const {
        return !other_ && next_ > 0 && next_ <= updates_.size() && updates_[next_ - 1].corrected_handling;
    }
    size_t quick_steers() const {
        size_t n = 0;
        for (const Kept& u : updates_) n += u.quick_steer;
        return n;
    }
    // Whether the replay turned out to be of another race than the one kept.
    bool other_race() const { return other_; }

    bool empty() const { return updates_.empty(); }
    size_t size() const { return updates_.size(); }
    size_t compared() const { return next_; }
    const Differences& found() const { return found_; }

private:
    struct Kept {
        uint32_t step = 0;
        uint32_t scale = 0;
        int32_t race_ms = 0;
        uint32_t first_car = 0;  // in cars_
        uint8_t cars = 0;
        bool quick_steer = false;
        uint8_t bit = 0;
        bool corrected_handling = false;
    };

    std::optional<std::string> CarDifference(size_t i, const Kept& then, const Update& now) {
        const std::string at = "update " + std::to_string(i) + ": ";
        if (then.cars != now.cars.size())
            return at + "there were " + std::to_string(then.cars) + " cars, now " + std::to_string(now.cars.size());
        for (size_t c = 0; c < now.cars.size(); ++c) {
            const uint32_t a = cars_[then.first_car + c];
            const Car& b = now.cars[c];
            if (a == Packed(b)) continue;
            found_.car_slot = b.slot;
            if ((a >> 24) != b.slot) return at + "car " + std::to_string(a >> 24) + " is now car " + std::to_string(b.slot);
            return at + "car " + std::to_string(b.slot) + " was elsewhere, now at " + std::to_string(Float(b.pos[0])) + " " +
                   std::to_string(Float(b.pos[1])) + " " + std::to_string(Float(b.pos[2]));
        }
        return std::nullopt;
    }

    std::vector<Kept> updates_;
    std::vector<uint32_t> cars_;  // Packed, one run per update
    bool last_kept_ = false;      // the update added last is in updates_
    size_t next_ = 0;
    bool other_ = false;
    Differences found_;
};

}  // namespace mc::replay_check
