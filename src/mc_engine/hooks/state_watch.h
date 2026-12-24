#pragma once
// What the state watch (state_watch.cpp) reads and when it speaks. No game needed.

#include <cstddef>
#include <cstdint>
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
