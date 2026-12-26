#pragma once
// What the state watch (state_watch.cpp) reads and when it speaks. No game needed.

#include <cstddef>
#include <bit>
#include <cstdint>
#include <optional>
#include <string>

namespace mc::state_watch {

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

// Whether the local player's car is damaged out, read the way the game's own test does it
// (sub_822A8A88: current damage at or past the car's limit). `read32` reads a guest word, `second`
// picks the car list the calling thread uses (sub_822A3998). Empty while there is no car.
template <class Read32>
std::optional<bool> LocalCarDamagedOut(Read32 read32, bool second) {
    constexpr uint32_t kCarManager = 0x82874374u;
    auto pointer = [](uint32_t p) { return p >= 0x40000000u && p < 0xC0000000u; };
    const uint32_t manager = read32(kCarManager);
    if (!pointer(manager)) return std::nullopt;
    if (static_cast<int32_t>(read32(manager + (second ? 260u : 132u))) <= 0) return std::nullopt;
    const uint32_t car = read32(manager + 4u * (second ? 34u : 2u));  // slot 0
    if (!pointer(car)) return std::nullopt;
    const uint32_t instance = read32(car + 48);
    if (!pointer(instance)) return std::nullopt;
    const uint32_t damage = read32(instance + 20);
    if (!pointer(damage)) return std::nullopt;
    const uint32_t limits = read32(damage + 8);
    if (!pointer(limits)) return std::nullopt;
    const float current = std::bit_cast<float>(read32(damage + 36));
    const float limit = std::bit_cast<float>(read32(limits + 24));
    if (!(limit > 0.0f)) return std::nullopt;
    return current >= limit;
}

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
