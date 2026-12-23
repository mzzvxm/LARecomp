#pragma once

// Shared, window-independent keyboard binding rules. The caller supplies the
// same key-name resolver as the input mapper; zero means an unknown key.
#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace larecomp::bindings {

enum class Group { Driving, Menus, Extra };
// Before entering the game, the title/sign-in mapper leaves both Start and
// menu actions live; in-game, Start and open menus are mutually exclusive.
enum Context : unsigned { Road = 1, Title = 4, Menu = 2 | Title, Everywhere = Road | Menu };
struct Action {
    std::string_view id, name, setting, defaults;
    Group group;
    unsigned contexts;
    bool required;
    // The default camera view, or -1 for an action without a camera view.
    int camera_view = -1;
};

inline constexpr std::array<Action, 43> kActions{{
        {"drive.accelerate", "Accelerate", "kb_drive_gas", "W,Up", Group::Driving, Road, false},
        {"drive.brake", "Brake / Reverse", "kb_drive_brake", "S,Down", Group::Driving, Road, false},
        {"drive.steer_left", "Steer Left", "kb_drive_steer_left", "A,Left", Group::Driving, Road, false},
        {"drive.steer_right", "Steer Right", "kb_drive_steer_right", "D,Right", Group::Driving, Road, false},
        {"drive.handbrake", "Handbrake", "kb_drive_handbrake", "Space", Group::Driving, Road, false},
        {"drive.weight", "Weight Transfer", "kb_drive_weight", "Control", Group::Driving, Road, false},
        {"drive.nitro", "Nitro", "kb_drive_nitro", "Shift,X,LMB", Group::Driving, Road, false},
        {"drive.headlights", "Headlights", "kb_drive_headlights", "H", Group::Driving, Road, false},
        {"drive.horn", "Horn", "kb_drive_horn", "G", Group::Driving, Road, false},
        {"drive.change_camera", "Change Camera", "kb_drive_camera", "V", Group::Driving, Road, false},
        {"drive.camera_1", "Camera 1", "kb_drive_camera_1_keys", "1", Group::Driving, Road, false, 4},
        {"drive.camera_2", "Camera 2", "kb_drive_camera_2_keys", "2", Group::Driving, Road, false, 0},
        {"drive.camera_3", "Camera 3", "kb_drive_camera_3_keys", "3", Group::Driving, Road, false, 3},
        {"drive.camera_4", "Camera 4", "kb_drive_camera_4_keys", "4", Group::Driving, Road, false, 2},
        {"drive.camera_5", "Camera 5", "kb_drive_camera_5_keys", "5", Group::Driving, Road, false, 1},
        {"drive.look_back", "Look Back", "kb_drive_lookback", "R,RMB", Group::Driving, Road, false},
        {"drive.map", "Map", "kb_drive_map", "M", Group::Driving, Road, false},
        {"drive.talk", "Talk", "kb_drive_talk", "T", Group::Driving, Road, false},
        {"drive.shift_up", "Shift Up", "kb_drive_shift_up", "E", Group::Driving, Road, false},
        {"drive.shift_down", "Shift Down", "kb_drive_shift_down", "Q", Group::Driving, Road, false},
        {"drive.music_next", "Next Song", "kb_drive_music_next", "Period", Group::Driving, Road, false},
        {"drive.music_pause", "Music On / Off", "kb_drive_music_pause", "P", Group::Driving, Road, false},
        {"drive.popup_select", "Pop-up Select", "kb_drive_popup_select", "", Group::Driving, Road, false},
        {"drive.popup_back", "Pop-up Back", "kb_drive_popup_back", "", Group::Driving, Road, false},
        {"drive.special", "Special Ability", "kb_drive_special", "F", Group::Driving, Road, false},
        {"menu.up", "Up", "kb_ui_up", "Up,W", Group::Menus, Menu, true},
        {"menu.down", "Down", "kb_ui_down", "Down,S", Group::Menus, Menu, true},
        {"menu.left", "Left", "kb_ui_left", "Left,A", Group::Menus, Menu, true},
        {"menu.right", "Right", "kb_ui_right", "Right,D", Group::Menus, Menu, true},
        {"menu.accept", "Accept", "kb_ui_accept", "Return,Space", Group::Menus, Menu, true},
        {"menu.back", "Back", "kb_ui_back", "Escape,Backspace", Group::Menus, Menu, true},
        {"menu.x", "X", "kb_ui_x", "X", Group::Menus, Menu, false},
        {"menu.y", "Y", "kb_ui_y", "Y", Group::Menus, Menu, false},
        {"menu.previous_tab", "Previous Tab", "kb_ui_lb", "Q", Group::Menus, Menu, false},
        {"menu.next_tab", "Next Tab", "kb_ui_rb", "E", Group::Menus, Menu, false},
        {"menu.left_trigger", "Left Trigger", "kb_ui_lt", "PageUp", Group::Menus, Menu, false},
        {"menu.right_trigger", "Right Trigger", "kb_ui_rt", "PageDown", Group::Menus, Menu, false},
        {"menu.map_gps", "Map / GPS", "kb_ui_select", "Tab", Group::Menus, Menu, false},
        {"menu.start_pause", "Start / Pause", "kb_ui_start", "Return,Escape", Group::Menus, Road | Title, true},
        {"extra.l4", "L4", "extra_button_l4", "", Group::Extra, Everywhere, false},
        {"extra.l5", "L5", "extra_button_l5", "", Group::Extra, Everywhere, false},
        {"extra.r4", "R4", "extra_button_r4", "", Group::Extra, Everywhere, false},
        {"extra.r5", "R5", "extra_button_r5", "", Group::Extra, Everywhere, false},
    }};
inline constexpr const std::array<Action, 43>& actions() { return kActions; }

using Values = std::vector<std::string>;
using Resolver = int (*)(std::string_view);

inline Values defaults() {
    Values result;
    for (const auto& a : actions()) result.emplace_back(a.defaults);
    return result;
}

inline std::vector<std::string> split(std::string_view text) {
    std::vector<std::string> parts;
    size_t start = 0;
    for (;;) {
        const size_t end = text.find(',', start);
        parts.emplace_back(text.substr(start, end == std::string_view::npos ? end : end - start));
        if (end == std::string_view::npos) return parts;
        start = end + 1;
    }
}
inline std::string join(const std::vector<std::string>& parts) {
    std::string result;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) result += ',';
        result += parts[i];
    }
    return result;
}
inline size_t slot_count(std::string_view text) { return split(text).size(); }
inline std::string slot(std::string_view text, size_t index) {
    auto parts = split(text);
    return index < parts.size() ? parts[index] : std::string{};
}
inline std::string_view trim(std::string_view s) {
    constexpr std::string_view ws = " \t\r\n";
    const auto first = s.find_first_not_of(ws);
    if (first == s.npos) return {};
    return s.substr(first, s.find_last_not_of(ws) - first + 1);
}
inline int key_id(std::string_view token, Resolver resolve) {
    token = trim(token);
    const size_t plus = token.rfind('+');
    if (plus != token.npos) token = trim(token.substr(plus + 1));
    return token.empty() ? 0 : resolve(token);
}
inline size_t usable(std::string_view value, Resolver resolve) {
    size_t n = 0;
    for (const auto& part : split(value)) if (key_id(part, resolve)) ++n;
    return n;
}
inline bool intercepted(const Values& values, int id, Resolver resolve) {
    if (!id) return false;
    for (size_t i = 0; i < actions().size(); ++i)
        if (actions()[i].group == Group::Extra)
            for (const auto& host : split(values[i]))
                if (key_id(host, resolve) == id) return true;
    return false;
}
inline size_t usable_action(const Values& values, size_t index, Resolver resolve) {
    size_t n = 0;
    for (const auto& part : split(values[index])) {
        const int id = key_id(part, resolve);
        if (!id) continue;
        if (actions()[index].group == Group::Extra || !intercepted(values, id, resolve)) ++n;
    }
    return n;
}

// FlashNavigator has 64 entries: 24 are the game's original pad bindings and
// six are the menu mouse's virtual buttons. The remainder is populated in
// this order by keyboard_native.cpp, including duplicates and intercepted
// keys. Counting the slots as well as the setting text prevents a long list
// earlier in the mapper from silently removing the last usable navigation key.
inline constexpr size_t kMenuMapperKeyCapacity = 34;
inline constexpr std::array<size_t, 14> kMenuMapperOrder = {
    29, 30, 31, 32, 33, 34, 35, 36, 25, 26, 27, 28, 37, 38};
template <size_t N>
constexpr bool menu_mapper_order_matches(const std::array<std::string_view, N>& settings) {
    if (N != kMenuMapperOrder.size()) return false;
    for (size_t i = 0; i < N; ++i)
        if (kMenuMapperOrder[i] >= actions().size() || settings[i] != actions()[kMenuMapperOrder[i]].setting)
            return false;
    return true;
}
inline size_t usable_mapped_menu_action(const Values& values, size_t index, Resolver resolve,
                                        Resolver mapper_resolve = nullptr) {
    if (!mapper_resolve) mapper_resolve = resolve;
    size_t consumed = 0, usable_count = 0;
    for (size_t action : kMenuMapperOrder) {
        for (const auto& part : split(values[action])) {
            if (!key_id(part, mapper_resolve)) continue;
            if (consumed++ >= kMenuMapperKeyCapacity) continue;
            const int id = key_id(part, resolve);
            if (!id) continue;
            if (action == index && !intercepted(values, id, resolve)) ++usable_count;
        }
    }
    return usable_count;
}

enum class Choice { Ask, Replace, KeepBoth, Cancel };
enum class Status { Applied, Conflict, Cancelled, Required, Intercepted, Invalid };
struct Result {
    Status status;
    std::vector<size_t> conflicts;
    bool intercepted = false;
};

// The radio's keys arrived after players had already rebound others.
inline bool is_radio(const Action& a) {
    return a.setting == "kb_drive_music_next" || a.setting == "kb_drive_music_pause";
}
// Whether another road action or extra button holds the default key of this radio row.
inline bool radio_default_taken(const Values& values, size_t index, Resolver resolve) {
    const int id = key_id(actions()[index].defaults, resolve);
    for (size_t j = 0; id && j < actions().size(); ++j) {
        if (is_radio(actions()[j]) || !(actions()[j].contexts & Road)) continue;
        for (const auto& part : split(values[j]))
            if (key_id(part, resolve) == id) return true;
    }
    return false;
}
// A radio row nobody has set starts empty when its default key is taken, and has the default again once that key is free.
// `never_set` says which rows still carry LARecomp's own value; returns the rows to change and their new text.
inline std::vector<std::pair<size_t, std::string>> radio_default_changes(const Values& values,
                                                                        const std::vector<bool>& never_set, Resolver resolve) {
    std::vector<std::pair<size_t, std::string>> changes;
    if (values.size() != actions().size() || never_set.size() != actions().size() || !resolve) return changes;
    for (size_t i = 0; i < actions().size(); ++i) {
        if (!is_radio(actions()[i]) || !never_set[i]) continue;
        std::string want = radio_default_taken(values, i, resolve) ? std::string{} : std::string(actions()[i].defaults);
        if (values[i] != want) changes.emplace_back(i, std::move(want));
    }
    return changes;
}
// The radio rows whose line a keyboard page save has to write: the ones the player edited, and the ones it leaves on a
// default key that another row holds (the player chose Keep both; without a line the next start would empty the row).
inline std::vector<size_t> radio_rows_to_keep(const Values& values, const std::vector<bool>& edited, Resolver resolve) {
    std::vector<size_t> rows;
    if (values.size() != actions().size() || edited.size() != actions().size() || !resolve) return rows;
    for (size_t i = 0; i < actions().size(); ++i)
        if (is_radio(actions()[i]) &&
            (edited[i] || (values[i] == actions()[i].defaults && radio_default_taken(values, i, resolve))))
            rows.push_back(i);
    return rows;
}

// No changes are committed unless all required actions remain usable. Conflict
// lists name actions, including extra-button host keys that intercept input.
inline Result edit(Values& values, size_t index, size_t position, std::string_view key,
                   Choice choice, Resolver resolve, Resolver mapper_resolve = nullptr) {
    const auto& list = actions();
    if (values.size() != list.size() || index >= list.size() || !resolve)
        return {Status::Invalid, {}, false};
    if (choice == Choice::Cancel) return {Status::Cancelled, {}, false};
    if (trim(key).empty() && position >= slot_count(values[index])) return {Status::Applied, {}, false};
    const int id = key_id(key, resolve);
    if (!trim(key).empty() && !id) return {Status::Invalid, {}, false};

    std::vector<size_t> conflicts;
    bool intercepted = false;
    if (id) for (size_t i = 0; i < list.size(); ++i) {
        if (i == index || !(list[i].contexts & list[index].contexts)) continue;
        bool matches = false;
        for (const auto& part : split(values[i])) if (key_id(part, resolve) == id) matches = true;
        if (!matches) continue;
        conflicts.push_back(i);
        if (list[i].group == Group::Extra || list[index].group == Group::Extra) intercepted = true;
    }
    if (!conflicts.empty() && choice == Choice::Ask) return {Status::Conflict, conflicts, intercepted};
    if (intercepted && choice == Choice::KeepBoth) return {Status::Intercepted, conflicts, true};

    Values next = values;
    if (choice == Choice::Replace) for (const size_t i : conflicts) {
        auto parts = split(next[i]);
        for (auto& part : parts) if (key_id(part, resolve) == id) part.clear();
        next[i] = join(parts);
    }
    auto parts = split(next[index]);
    if (position >= parts.size()) parts.resize(position + 1);
    parts[position] = std::string(key);
    next[index] = join(parts);
    for (size_t i = 0; i < list.size(); ++i) {
        if (!list[i].required) continue;
        if (usable_action(values, i, resolve) && !usable_action(next, i, resolve))
            return {Status::Required, conflicts, intercepted};
        if (usable_mapped_menu_action(values, i, resolve, mapper_resolve) &&
            !usable_mapped_menu_action(next, i, resolve, mapper_resolve))
            return {Status::Required, conflicts, intercepted};
    }
    values = std::move(next);
    return {Status::Applied, conflicts, intercepted};
}

inline Result reset_keyboard(Values& values, Resolver resolve, bool confirmed) {
    if (values.size() != actions().size() || !resolve) return {Status::Invalid, {}, false};
    Values next = values;
    for (size_t i = 0; i < next.size(); ++i)
        if (actions()[i].group != Group::Extra) next[i] = actions()[i].defaults;
    std::vector<size_t> interceptors;
    for (size_t i = 0; i < next.size(); ++i) {
        if (actions()[i].group != Group::Extra) continue;
        bool matched = false;
        for (const auto& host : split(next[i])) {
            const int id = key_id(host, resolve);
            if (!id) continue;
            for (size_t j = 0; j < next.size(); ++j) {
                if (actions()[j].group == Group::Extra) continue;
                for (const auto& token : split(next[j]))
                    if (key_id(token, resolve) == id) matched = true;
            }
        }
        if (matched) interceptors.push_back(i);
    }
    if (!interceptors.empty() && !confirmed) return {Status::Conflict, interceptors, true};
    values = std::move(next);
    return {Status::Applied, interceptors, !interceptors.empty()};
}
inline Result reset_keyboard(Values& values, std::array<std::string, 5>& camera_views,
                             Resolver resolve, bool confirmed) {
    auto result = reset_keyboard(values, resolve, confirmed);
    if (result.status != Status::Applied) return result;
    size_t camera = 0;
    for (const auto& action : actions())
        if (action.camera_view >= 0 && camera < camera_views.size())
            camera_views[camera++] = std::to_string(action.camera_view);
    return result;
}
inline void reset_extra(Values& values) {
    if (values.size() != actions().size()) return;
    for (size_t i = 0; i < values.size(); ++i)
        if (actions()[i].group == Group::Extra) values[i] = actions()[i].defaults;
}
enum class Capture { Bind, Cancel, Clear };
inline Capture capture(std::string_view key, bool explicit_choice) {
    if (!explicit_choice && key == "Escape") return Capture::Cancel;
    if (!explicit_choice && key == "Backspace") return Capture::Clear;
    return Capture::Bind;
}

} // namespace larecomp::bindings
