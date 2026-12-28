// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Where the chat box goes, and the small rules of its text: the parts that need
// no ImGui, no SDK and no game (chat_layout_test.cpp checks them).
//

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace larecomp::chat {

struct Box {
    float x = 0, y = 0, w = 0, h = 0;
};

// What the settings keep. The size is a share of the screen and the position a
// share of the room left around the box, so a box against an edge stays there on
// another resolution. Negative = the default for that value.
struct Layout {
    double x = -1, y = -1, w = -1, h = -1;
};

constexpr float kScreenMargin = 16.0f;

struct SizeLimits {
    float min_w, min_h, max_w, max_h;
};

// `font` is the theme's text size, before the player's own text size.
inline SizeLimits Limits(float screen_w, float screen_h, float font) {
    SizeLimits l{};
    l.max_w = std::max(1.0f, screen_w - 2 * kScreenMargin);
    l.max_h = std::max(1.0f, screen_h - 2 * kScreenMargin);
    l.min_w = std::min(l.max_w, font * 15.0f);
    l.min_h = std::min(l.max_h, font * 8.0f);
    return l;
}

inline double Share(double value, double fallback) {
    return std::isfinite(value) && value >= 0 ? std::min(value, 1.0) : fallback;
}

inline Box Place(const Layout& layout, float screen_w, float screen_h, float font) {
    const SizeLimits l = Limits(screen_w, screen_h, font);
    const double w = Share(layout.w, std::max(font * 22.0f, screen_w * 0.32f) / std::max(1.0f, screen_w));
    const double h = Share(layout.h, std::max(font * 12.0f, screen_h * 0.34f) / std::max(1.0f, screen_h));
    Box box;
    box.w = std::clamp(static_cast<float>(w * screen_w), l.min_w, l.max_w);
    box.h = std::clamp(static_cast<float>(h * screen_h), l.min_h, l.max_h);
    // Left edge, under the game's own HUD text.
    box.x = kScreenMargin + static_cast<float>((l.max_w - box.w) * Share(layout.x, 0.0));
    box.y = kScreenMargin + static_cast<float>((l.max_h - box.h) * Share(layout.y, 0.62));
    return box;
}

// The box on whole pixels, as it is drawn. A kept place was saved as a rounded share of the screen and can come
// back a fraction short of its pixel, which would draw the box one pixel off.
inline Box Whole(const Box& box) {
    return {std::round(box.x), std::round(box.y), std::round(box.w), std::round(box.h)};
}

// The layout after the player dragged the box from `from` to `to`. A size that
// did not change keeps what the settings had, the default included.
inline Layout Dragged(Layout layout, const Box& from, const Box& to, float screen_w, float screen_h) {
    if (std::abs(to.w - from.w) >= 1.0f) layout.w = std::clamp(to.w / std::max(1.0f, screen_w), 0.0f, 1.0f);
    if (std::abs(to.h - from.h) >= 1.0f) layout.h = std::clamp(to.h / std::max(1.0f, screen_h), 0.0f, 1.0f);
    const float room_x = screen_w - 2 * kScreenMargin - to.w;
    const float room_y = screen_h - 2 * kScreenMargin - to.h;
    layout.x = room_x >= 1.0f ? std::clamp((to.x - kScreenMargin) / room_x, 0.0f, 1.0f) : 0.0f;
    layout.y = room_y >= 1.0f ? std::clamp((to.y - kScreenMargin) / room_y, 0.0f, 1.0f) : 0.0f;
    return layout;
}

// The closed chat's new lines: as tall as they need, on the side of the open box
// that is nearest to the screen's edge.
inline Box PopupBox(const Box& box, float height, float screen_h) {
    Box popup = box;
    popup.h = std::min(height, box.h);
    if (box.y + box.h * 0.5f > screen_h * 0.5f) popup.y = box.y + box.h - popup.h;
    return popup;
}

inline char LowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }

inline bool WordByte(char c) {
    const uint8_t u = static_cast<uint8_t>(c);
    return u >= 0x80 || c == '_' || (c >= '0' && c <= '9') || (LowerAscii(c) >= 'a' && LowerAscii(c) <= 'z');
}

// Whether `text` says `nick` as a word of its own, in any case.
inline bool Mentions(std::string_view text, std::string_view nick) {
    if (nick.empty()) return false;
    for (size_t at = 0; at + nick.size() <= text.size(); ++at) {
        const bool same = std::equal(nick.begin(), nick.end(), text.begin() + static_cast<std::ptrdiff_t>(at),
                                     [](char a, char b) { return LowerAscii(a) == LowerAscii(b); });
        if (!same) continue;
        const size_t end = at + nick.size();
        if ((at == 0 || !WordByte(text[at - 1])) && (end == text.size() || !WordByte(text[end]))) return true;
    }
    return false;
}

// Which of `count` colours a name gets: the same one on every PC.
inline size_t NameColorIndex(std::string_view name, size_t count) {
    uint32_t hash = 2166136261u;
    for (const char c : name) hash = (hash ^ static_cast<uint8_t>(LowerAscii(c))) * 16777619u;
    return count ? (hash ^ (hash >> 16)) % count : 0;
}

// The lines this player sent, for the up and down arrows.
class SentHistory {
public:
    void Add(const std::string& line) {
        if (lines_.empty() || lines_.back() != line) lines_.push_back(line);
        if (lines_.size() > kMax) lines_.erase(lines_.begin());
        DiscardDraft();
    }
    void DiscardDraft() {
        at_ = lines_.size();
        unsent_.clear();
    }
    // The line before / after the one shown; `shown` is what the field has now.
    // Null when there is none that way.
    const std::string* Older(std::string_view shown) {
        if (at_ == 0 || lines_.empty()) return nullptr;
        if (at_ >= lines_.size()) unsent_ = shown;
        at_ = std::min(at_, lines_.size()) - 1;
        return &lines_[at_];
    }
    const std::string* Newer() {
        if (at_ >= lines_.size()) return nullptr;
        ++at_;
        return at_ == lines_.size() ? &unsent_ : &lines_[at_];
    }

private:
    static constexpr size_t kMax = 20;
    std::vector<std::string> lines_;
    std::string unsent_;  // what was being typed when the arrows took over
    size_t at_ = 0;
};

}  // namespace larecomp::chat
