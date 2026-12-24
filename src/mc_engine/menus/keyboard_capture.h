#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace larecomp::keyboard_menu {

// Window thread supplies down/up events; the guest UI starts and takes a
// capture. Keep consuming until the captured press is released, so it cannot
// also operate the menu. No operating-system keyboard polling is involved.
class CaptureGate {
public:
    bool event(int id, bool down, bool repeat) {
        std::lock_guard lock(mutex_);
        if (id <= 0 || id >= 255) return false;
        const bool was_clear = !any_held();
        const auto word = size_t(id) >> 6;
        const uint64_t mask = uint64_t(1) << (id & 63);
        if (down) held_[word] |= mask;
        else held_[word] &= ~mask;
        if (!mode_) return false;
        if (mode_ == 1) {
            if (down && id != 18) alt_candidate_ = false;
            if (down && !repeat && was_clear) {
                if (id == 18) alt_candidate_ = true;
                else if (!result_) result_ = id;
            } else if (!down && id == 18 && alt_candidate_) {
                alt_candidate_ = false;
                if (!any_held() && !result_) result_ = id;
            }
        }
        if (mode_ == 2 && !any_held()) mode_ = 0;
        return true;
    }
    // Test hooks run after the whole operation, with no gate lock held.
    template <typename AfterEvent> bool event_with(int id, bool down, bool repeat, AfterEvent after_event) {
        const bool consumed = event(id, down, repeat);
        after_event();
        return consumed;
    }
    // A press taken back after it was seen (input/steam_echo_core.h): the capture goes on waiting. Too late once
    // the guest has taken the result.
    void retract(int id) {
        std::lock_guard lock(mutex_);
        if (id <= 0 || id >= 255) return;
        held_[size_t(id) >> 6] &= ~(uint64_t(1) << (id & 63));
        if (result_ == id) result_ = 0;
    }
    void begin() {
        std::lock_guard lock(mutex_);
        result_ = 0; alt_candidate_ = false; mode_ = 1;
    }
    int take() {
        std::lock_guard lock(mutex_);
        const int result = result_; result_ = 0; return result;
    }
    void finish() {
        std::lock_guard lock(mutex_);
        if (mode_ == 1) mode_ = any_held() ? 2 : 0;
    }
    template <typename AfterFinish> void finish_with(AfterFinish after_finish) {
        finish();
        after_finish();
    }
    void focus_lost() {
        std::lock_guard lock(mutex_);
        held_.fill(0);
        alt_candidate_ = false;
        if (mode_ == 1) result_ = -1;
        else mode_ = 0;
    }
    bool active() const {
        std::lock_guard lock(mutex_);
        return mode_ != 0;
    }

private:
    // Every caller holds mutex_.
    bool any_held() const {
        for (const auto word : held_) if (word) return true;
        return false;
    }
    mutable std::mutex mutex_;
    std::array<uint64_t, 4> held_{};
    int mode_ = 0;
    int result_ = 0;
    bool alt_candidate_ = false;
};

inline CaptureGate& capture_gate() {
    static auto* gate = new CaptureGate;
    return *gate;
}

}  // namespace larecomp::keyboard_menu
