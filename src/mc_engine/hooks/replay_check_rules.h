#pragma once
//
// What a race's updates looked like, kept to say where a replay of it first went another way
// (hooks/replay_check.cpp). Pure: replay_check_test.cpp compiles it alone.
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
};

inline float Float(uint32_t bits) {
    float f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

// The first differences between a race and its replay, one for the cars and one for the time.
struct Differences {
    std::optional<std::string> cars;
    std::optional<std::string> time;
};

class Record {
public:
    // Longer than 80 minutes of race at 60 FPS; a longer one is checked up to here.
    static constexpr size_t kMaxUpdates = 300000;

    void Clear() {
        updates_.clear();
        Restart();
    }
    // The replay starts from the beginning.
    void Restart() {
        next_ = 0;
        other_ = false;
        found_ = {};
    }
    void Add(Update update) {
        if (updates_.size() < kMaxUpdates) updates_.push_back(std::move(update));
    }
    // `recorded_bit` is the bit the replay itself holds for this update. When it is not the one
    // kept here, the replay is of another race (a saved one, loaded from the menu).
    void Compare(const Update& now, uint8_t recorded_bit) {
        const size_t i = next_++;
        if (i >= updates_.size()) return;
        if (recorded_bit != updates_[i].bit) other_ = true;
        if (other_) return;
        const Update& then = updates_[i];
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
        if (!updates_.empty() && updates_.size() < kMaxUpdates) updates_.back().bit = bit;
    }
    // Marks the update being recorded.
    void NoteQuickSteer() {
        if (!updates_.empty() && updates_.size() < kMaxUpdates) updates_.back().quick_steer = true;
    }
    // Whether the update the replay is in took the quick rate.
    bool QuickSteer() const { return !other_ && next_ > 0 && next_ <= updates_.size() && updates_[next_ - 1].quick_steer; }
    size_t quick_steers() const {
        size_t n = 0;
        for (const Update& u : updates_) n += u.quick_steer;
        return n;
    }
    // Whether the replay turned out to be of another race than the one kept.
    bool other_race() const { return other_; }

    bool empty() const { return updates_.empty(); }
    size_t size() const { return updates_.size(); }
    size_t compared() const { return next_; }
    const Differences& found() const { return found_; }

private:
    static std::optional<std::string> CarDifference(size_t i, const Update& then, const Update& now) {
        const std::string at = "update " + std::to_string(i) + ": ";
        if (then.cars.size() != now.cars.size())
            return at + "there were " + std::to_string(then.cars.size()) + " cars, now " + std::to_string(now.cars.size());
        for (size_t c = 0; c < then.cars.size(); ++c) {
            const Car& a = then.cars[c];
            const Car& b = now.cars[c];
            if (a.slot != b.slot) return at + "car " + std::to_string(a.slot) + " is now car " + std::to_string(b.slot);
            for (int k = 0; k < 3; ++k) {
                if (a.pos[k] != b.pos[k])
                    return at + "car " + std::to_string(a.slot) + " " + "xyz"[k] + " was " + std::to_string(Float(a.pos[k])) + ", now " + std::to_string(Float(b.pos[k]));
            }
        }
        return std::nullopt;
    }

    std::vector<Update> updates_;
    size_t next_ = 0;
    bool other_ = false;
    Differences found_;
};

}  // namespace mc::replay_check
