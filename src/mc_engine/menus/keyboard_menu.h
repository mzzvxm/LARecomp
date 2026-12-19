#pragma once

#include "../input/key_bindings.h"

#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace larecomp::keyboard_menu {

enum class Screen {
    Page, Slots, ExtraSlots, Capture, ChooseSpecial, Conflict, Required,
    ResetKeyboard, ResetWarning, ResetExtra, SaveError
};

inline size_t utf8_prefix(std::string_view text, size_t max_bytes) {
    size_t end = std::min(text.size(), max_bytes);
    while (end && end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
    return end;
}

inline std::string_view short_key_name(std::string_view name) {
    constexpr std::pair<std::string_view, std::string_view> names[] = {
        {"PrintScreen", "PrtSc"}, {"ScrollLock", "ScrLk"},
        {"NumpadEnter", "Num Ent"}, {"NumpadSlash", "Num /"},
        {"NumpadStar", "Num *"}, {"NumpadPlus", "Num +"}, {"NumpadMinus", "Num -"},
        {"MouseWheelUp", "Wheel Up"}, {"MouseWheelDown", "Wheel Dn"},
        {"WheelDown", "Wheel Dn"},
        {"Backspace", "Bksp"}, {"Semicolon", "Semicol"}, {"Backslash", "Bkslash"},
    };
    const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; };
    for (const auto& [full, compact] : names) {
        if (full.size() != name.size()) continue;
        bool equal = true;
        for (size_t i = 0; i < full.size(); ++i) if (fold(full[i]) != fold(name[i])) { equal = false; break; }
        if (equal) return compact;
    }
    return {};
}

inline std::string_view narrow_key_name(std::string_view name) {
    constexpr std::pair<std::string_view, std::string_view> names[] = {
        {"Backtick", "BkTick"}, {"LBracket", "LBrkt"}, {"RBracket", "RBrkt"},
        {"PageDown", "PgDown"}, {"CapsLock", "CapsLk"},
        {"XButton1", "XBtn1"}, {"XButton2", "XBtn2"},
        {"WheelDown", "Whl Dn"}, {"MouseWheelDown", "Whl Dn"}, {"MouseWheelUp", "Whl Up"},
    };
    const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : c; };
    for (const auto& [full, compact] : names) {
        if (full.size() != name.size()) continue;
        bool equal = true;
        for (size_t i = 0; i < full.size(); ++i) if (fold(full[i]) != fold(name[i])) { equal = false; break; }
        if (equal) return compact;
    }
    return {};
}

inline std::string action_label(std::string_view name, size_t extra) {
    std::string label(name);
    const std::string suffix = extra ? " +" + std::to_string(extra) + " more" : "";
    constexpr size_t label_limit = 27;
    const size_t name_limit = suffix.size() < label_limit ? label_limit - suffix.size() : 0;
    if (label.size() > name_limit) {
        if (name_limit > 3) label = label.substr(0, utf8_prefix(label, name_limit - 3)) + "...";
        else label.resize(utf8_prefix(label, name_limit));
    }
    return label + suffix;
}

// The UI only presents this state and passes choices to it. In particular,
// the shared binding rules decide every edit, collision and reset.
class Controller {
public:
    struct RowCells { std::string action, first, second; };
    Controller(bindings::Values values, std::array<std::string, 5> views,
               bindings::Resolver resolver, bindings::Resolver mapper_resolver = nullptr)
        : values_(std::move(values)), views_(std::move(views)), resolver_(resolver), mapper_resolver_(mapper_resolver) {}

    Screen screen() const { return screen_; }
    const bindings::Values& values() const { return values_; }
    const std::array<std::string, 5>& views() const { return views_; }
    bool dirty() const { return dirty_; }
    size_t action() const { return action_; }
    size_t position() const { return position_; }
    const std::string& pending_key() const { return pending_key_; }
    const std::vector<size_t>& conflicts() const { return conflicts_; }
    bool intercepted() const { return intercepted_; }
    std::string_view interceptor_name() const {
        if (action_ < bindings::actions().size() && bindings::actions()[action_].group == bindings::Group::Extra)
            return bindings::actions()[action_].name;
        for (const size_t i : conflicts_)
            if (i < bindings::actions().size() && bindings::actions()[i].group == bindings::Group::Extra)
                return bindings::actions()[i].name;
        return {};
    }
    std::pair<std::string, std::string> reset_warning() const {
        for (const size_t i : conflicts_) {
            if (i >= values_.size() || bindings::actions()[i].group != bindings::Group::Extra) continue;
            for (const auto& host : bindings::split(values_[i])) {
                const int id = bindings::key_id(host, resolver_);
                if (!id) continue;
                for (const auto& item : bindings::actions()) {
                    if (item.group == bindings::Group::Extra) continue;
                    for (const auto& token : bindings::split(item.defaults))
                        if (bindings::key_id(token, resolver_) == id)
                            return {std::string(bindings::trim(token)), std::string(bindings::actions()[i].name)};
                }
            }
        }
        return {};
    }

    std::string slot_text(size_t action, size_t pos) const {
        if (action >= values_.size()) return {};
        const std::string raw = bindings::slot(values_[action], pos);
        if (bindings::trim(raw).empty()) return "Unbound";
        if (!bindings::key_id(raw, resolver_)) return raw + " (unsupported)";
        return raw;
    }
    std::string slot_compact(size_t action, size_t pos, size_t limit) const {
        if (action >= values_.size()) return {};
        std::string raw = bindings::slot(values_[action], pos);
        const bool empty = bindings::trim(raw).empty();
        if (empty) raw = "Unbound";
        const bool unsupported = !empty && !bindings::key_id(raw, resolver_);
        const std::string suffix = unsupported && limit >= 4 ? " (?)" : "";
        const size_t room = limit > suffix.size() ? limit - suffix.size() : 0;
        std::string text = raw;
        if (text.size() > room) {
            auto effective = bindings::trim(raw);
            const size_t plus = effective.rfind('+');
            if (plus != effective.npos) effective = bindings::trim(effective.substr(plus + 1));
            text = effective.size() <= room ? effective : short_key_name(effective);
            if (text.empty() || text.size() > room) text = unsupported ? "" : "?";
        }
        if (text.empty() && unsupported && limit > 1) {
            // Keep a recognizable name even when the longer unsupported
            // marker would consume most of the second column.
            auto effective = bindings::trim(raw);
            const size_t plus = effective.rfind('+');
            if (plus != effective.npos) effective = bindings::trim(effective.substr(plus + 1));
            const size_t narrow_room = limit - 1;
            text = effective.size() <= narrow_room ? effective : short_key_name(effective);
            if (text.empty() || text.size() > narrow_room) text = narrow_key_name(effective);
            if (!text.empty() && text.size() <= narrow_room) return text + "?";
        }
        // Long unsupported names can fall back to "(?)" and supported names
        // without a short form to "?", so different names can look alike.
        if (text.empty() && unsupported) return limit >= 3 ? "(?)" : "";
        return text + suffix;
    }
    size_t more(size_t action) const {
        if (action >= values_.size()) return 0;
        const size_t count = bindings::slot_count(values_[action]);
        return count > 2 ? count - 2 : 0;
    }
    RowCells row_cells(size_t action) const {
        if (action >= values_.size()) return {};
        return row_cells(action, bindings::actions()[action].name);
    }
    RowCells row_cells(size_t action, std::string_view name) const {
        if (action >= values_.size()) return {};
        // Keep the count in the wide action column. Shortening a key to one
        // character would make an empty slot indistinguishable from "Up".
        return {action_label(name, more(action)),
                slot_compact(action, 0, 10), slot_compact(action, 1, 8)};
    }
    size_t extra_count() const { return more(action_); }
    size_t add_position(size_t action) const {
        if (action >= values_.size()) return 0;
        for (size_t i = 0; i < 2; ++i)
            if (bindings::trim(bindings::slot(values_[action], i)).empty()) return i;
        return std::max<size_t>(2, bindings::slot_count(values_[action]));
    }

    void open_slots(size_t action) {
        if (action >= values_.size()) return;
        action_ = action;
        screen_ = Screen::Slots;
    }
    void expand(size_t action) {
        if (action >= values_.size()) return;
        action_ = action;
        screen_ = Screen::ExtraSlots;
    }
    void begin_capture(size_t action, size_t pos) {
        if (action >= values_.size()) return;
        capture_return_ = screen_ == Screen::ExtraSlots ? Screen::ExtraSlots :
                          screen_ == Screen::Slots ? Screen::Slots : Screen::Page;
        action_ = action;
        position_ = pos;
        pending_key_.clear();
        conflicts_.clear();
        intercepted_ = false;
        screen_ = Screen::Capture;
    }
    void choose_special(bool from_capture = true) {
        if (screen_ == Screen::Capture) {
            special_from_capture_ = from_capture;
            screen_ = Screen::ChooseSpecial;
        }
    }
    bindings::Status input(std::string_view key, bool explicit_choice) {
        if (screen_ != Screen::Capture && screen_ != Screen::ChooseSpecial)
            return bindings::Status::Invalid;
        switch (bindings::capture(key, explicit_choice)) {
        case bindings::Capture::Cancel:
            screen_ = capture_return_;
            return bindings::Status::Cancelled;
        case bindings::Capture::Clear: pending_key_.clear(); break;
        case bindings::Capture::Bind: pending_key_ = key; break;
        }
        return apply(bindings::Choice::Ask);
    }
    bindings::Status resolve_conflict(bindings::Choice choice) {
        if (screen_ != Screen::Conflict) return bindings::Status::Invalid;
        return apply(choice);
    }
    void ask_reset_keyboard() { screen_ = Screen::ResetKeyboard; }
    void ask_reset_extra() { screen_ = Screen::ResetExtra; }
    bindings::Status confirm_reset(bool yes) {
        if (screen_ != Screen::ResetKeyboard && screen_ != Screen::ResetWarning && screen_ != Screen::ResetExtra)
            return bindings::Status::Invalid;
        if (!yes) { screen_ = Screen::Page; return bindings::Status::Cancelled; }
        if (screen_ == Screen::ResetExtra) {
            const auto before = values_;
            bindings::reset_extra(values_);
            dirty_ = dirty_ || values_ != before;
            screen_ = Screen::Page;
            return bindings::Status::Applied;
        }
        const auto before = values_;
        const auto before_views = views_;
        auto result = bindings::reset_keyboard(values_, views_, resolver_, screen_ == Screen::ResetWarning);
        conflicts_ = std::move(result.conflicts);
        intercepted_ = result.intercepted;
        if (result.status == bindings::Status::Conflict) screen_ = Screen::ResetWarning;
        else if (result.status == bindings::Status::Applied) {
            dirty_ = dirty_ || values_ != before || views_ != before_views;
            screen_ = Screen::Page;
        }
        return result.status;
    }
    void saved(bool ok) {
        if (ok) { dirty_ = false; return; }
        if (screen_ != Screen::SaveError) error_return_ = screen_;
        screen_ = Screen::SaveError;
    }
    void dismiss() {
        switch (screen_) {
        case Screen::SaveError: screen_ = error_return_; break;
        case Screen::Required: screen_ = capture_return_; break;
        case Screen::ChooseSpecial: screen_ = special_from_capture_ ? Screen::Capture : capture_return_; break;
        case Screen::Conflict: screen_ = capture_return_; break;
        case Screen::Capture: screen_ = capture_return_; break;
        case Screen::ExtraSlots: screen_ = Screen::Page; break;
        case Screen::Slots: screen_ = Screen::Page; break;
        default: screen_ = Screen::Page; break;
        }
    }

private:
    bindings::Status apply(bindings::Choice choice) {
        const auto before = values_;
        auto result = bindings::edit(values_, action_, position_, pending_key_, choice, resolver_, mapper_resolver_);
        conflicts_ = std::move(result.conflicts);
        intercepted_ = result.intercepted;
        switch (result.status) {
        case bindings::Status::Applied:
            dirty_ = dirty_ || values_ != before;
            screen_ = capture_return_;
            break;
        case bindings::Status::Cancelled: screen_ = capture_return_; break;
        case bindings::Status::Conflict: screen_ = Screen::Conflict; break;
        case bindings::Status::Required: screen_ = Screen::Required; break;
        default: break;
        }
        return result.status;
    }

    bindings::Values values_;
    std::array<std::string, 5> views_;
    bindings::Resolver resolver_;
    bindings::Resolver mapper_resolver_;
    Screen screen_ = Screen::Page;
    Screen capture_return_ = Screen::Page;
    Screen error_return_ = Screen::Page;
    size_t action_ = 0;
    size_t position_ = 0;
    std::string pending_key_;
    std::vector<size_t> conflicts_;
    bool intercepted_ = false;
    bool dirty_ = false;
    bool special_from_capture_ = false;
};

}  // namespace larecomp::keyboard_menu
