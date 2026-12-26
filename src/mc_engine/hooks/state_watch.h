#pragma once
// What the state watch (state_watch.cpp) reads and when it speaks. No game needed.

#include <cstddef>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

namespace mc::state_watch {

// Whether a guest word can be the address of one of the game's objects.
inline bool IsGuestObject(uint32_t address) { return address >= 0x40000000u && address < 0xC0000000u; }

// A game string for a log line: at most `max` bytes, what does not print as '?'. Empty for address 0.
inline std::string GuestText(const uint8_t* base, uint32_t address, size_t max = 96) {
    std::string out;
    if (address == 0) return out;
    for (size_t i = 0; i < max; ++i) {
        const char c = static_cast<char>(base[address + i]);
        if (c == '\0') break;
        out.push_back(c >= 0x20 && c < 0x7F ? c : '?');
    }
    return out;
}

// Guest memory is read with `read32`, which reads a guest word. `second` picks the car list the
// calling thread uses (sub_822A3998).

// The local player's car, or 0 while there is none.
template <class Read32>
uint32_t LocalCar(Read32 read32, bool second) {
    constexpr uint32_t kCarManager = 0x82874374u;
    const uint32_t manager = read32(kCarManager);
    if (!IsGuestObject(manager)) return 0;
    if (static_cast<int32_t>(read32(manager + (second ? 260u : 132u))) <= 0) return 0;
    const uint32_t car = read32(manager + 4u * (second ? 34u : 2u));  // slot 0
    return IsGuestObject(car) ? car : 0;
}

struct CarDamage {
    float current = 0.0f;
    float limit = 0.0f;  // damaged out at or past it
};

// A car's damage, read the way the game's own test does it (sub_822A8A88). Empty when the car or
// any part of its damage data is missing.
template <class Read32>
std::optional<CarDamage> ReadCarDamage(Read32 read32, uint32_t car) {
    if (!IsGuestObject(car)) return std::nullopt;
    const uint32_t instance = read32(car + 48);
    if (!IsGuestObject(instance)) return std::nullopt;
    const uint32_t damage = read32(instance + 20);
    if (!IsGuestObject(damage)) return std::nullopt;
    const uint32_t limits = read32(damage + 8);
    if (!IsGuestObject(limits)) return std::nullopt;
    return CarDamage{std::bit_cast<float>(read32(damage + 36)), std::bit_cast<float>(read32(limits + 24))};
}

// Whether the local player's car is damaged out. Empty while there is no car.
template <class Read32>
std::optional<bool> LocalCarDamagedOut(Read32 read32, bool second) {
    const std::optional<CarDamage> damage = ReadCarDamage(read32, LocalCar(read32, second));
    if (!damage || !(damage->limit > 0.0f)) return std::nullopt;
    return damage->current >= damage->limit;
}

// Who asked for a repair.
// A quick repair is the game's other one: it clears the damage value, but not all a full repair does.
enum class RepairBy { kRaceMenu, kRaceMenuQuick, kMenuScript, kGameCode, kJoiningOnline };

// The log lines about repairs of the local player's car: one for each repair, and one more if the
// damage is up again soon after it. A player who says YES and still has a damaged car sends a log
// that shows whether the repair ran, what it did, and whether the damage came back.
class RepairLog {
public:
    static constexpr int64_t kWatchMs = 10000;
    static constexpr float kNoticeable = 0.5f;

    // `before` and `after` are empty when the car's damage could not be read.
    std::string Repaired(RepairBy by, uint32_t car, std::optional<float> before, std::optional<float> after,
                         int64_t now_ms) {
        car_ = car;
        after_ = after;
        at_ms_ = now_ms;
        watching_ = after.has_value();
        return std::string("asked by ") + Name(by) + ": damage " + Number(before) + " before, " + Number(after) +
               " after";
    }

    // Called once an update with the local car and its damage. Gives a line at most once a repair.
    std::optional<std::string> Poll(uint32_t car, std::optional<float> current, int64_t now_ms) {
        if (!watching_) return std::nullopt;
        if (now_ms - at_ms_ > kWatchMs) {
            watching_ = false;
            return std::nullopt;
        }
        if (!current || !(*current > *after_ + kNoticeable)) return std::nullopt;
        watching_ = false;
        const int64_t tenths = (now_ms - at_ms_) / 100;
        return "damage is up again: " + Number(current) + ", " + std::to_string(tenths / 10) + "." +
               std::to_string(tenths % 10) + " s after the repair" + (car == car_ ? "" : " (another car object)");
    }

    bool Watching() const { return watching_; }

private:
    static const char* Name(RepairBy by) {
        switch (by) {
            case RepairBy::kRaceMenu: return "a race menu";
            case RepairBy::kRaceMenuQuick: return "a race menu (quick repair)";
            case RepairBy::kMenuScript: return "a garage or menu script";
            case RepairBy::kGameCode: return "the game";
            case RepairBy::kJoiningOnline: return "joining an online game";
        }
        return "?";
    }
    static std::string Number(std::optional<float> value) {
        if (!value) return "unknown";
        char text[32];
        std::snprintf(text, sizeof(text), "%.1f", static_cast<double>(*value));
        return text;
    }

    uint32_t car_ = 0;
    std::optional<float> after_;
    int64_t at_ms_ = 0;
    bool watching_ = false;
};

// Logs when the local player's car becomes damaged out and when it stops being so. The game
// thread calls it once per update; it only reads.
void PollLocalCar(const uint8_t* base, uint32_t r13);

// True when a value differs from the last one seen; the value it starts with is not news.
class Change {
public:
    explicit Change(bool start) : last_(start) {}
    bool To(bool value) {
        if (value == last_) return false;
        last_ = value;
        return true;
    }

private:
    bool last_;
};

}  // namespace mc::state_watch
