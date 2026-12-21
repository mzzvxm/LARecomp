#pragma once
// The pop-up notice timer. A notice posted before the pop-up has drawn its
// first frame (the boot version refusal) is held until that frame and then
// shown for 5 s, so the player always sees it; a notice posted while the
// pop-up already exists shows for 5 s from the post. Pure and testable.
#include <cstdint>
#include <string>

namespace larecomp {

class ToastNotice {
public:
    static constexpr int64_t kShowMs = 5000;

    void Post(const std::string& text, int64_t now_ms, bool popup_drawn) {
        if (text.empty()) return;
        text_ = text;
        pending_ = !popup_drawn;
        until_ms_ = popup_drawn ? now_ms + kShowMs : 0;
    }

    // Called once per frame the pop-up can draw; returns the sentence to show
    // (empty when none).
    std::string Draw(int64_t now_ms) {
        if (text_.empty()) return {};
        if (pending_) {
            pending_ = false;
            until_ms_ = now_ms + kShowMs;
            return text_;
        }
        if (now_ms >= until_ms_) {
            text_.clear();
            return {};
        }
        return text_;
    }

private:
    std::string text_;
    int64_t until_ms_ = 0;
    bool pending_ = false;
};

}  // namespace larecomp
