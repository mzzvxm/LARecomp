#include "key_bindings.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <unordered_map>

using namespace larecomp::bindings;

static int checks = 0;
static void check(bool ok, const char* message) {
    ++checks;
    if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}

// A stand-in for the input system's key-name resolver. The rules must use key
// identity, not spelling, and must not count unsupported names as usable.
static int resolve(std::string_view name) {
    static const std::unordered_map<std::string, int> keys = {
        {"W", 1}, {"Up", 2}, {"S", 3}, {"Down", 4}, {"A", 5}, {"Left", 6},
        {"D", 7}, {"Right", 8}, {"Return", 9}, {"Space", 10}, {"Escape", 11},
        {"Backspace", 12}, {"Shift", 13}, {"X", 14}, {"LMB", 15}, {"Mouse1", 15},
        {"Q", 16}, {"E", 17}, {"F1", 18}, {"F2", 19}, {"Control", 20},
        {"1", 21}, {"2", 22}, {"3", 23}, {"4", 24}, {"5", 25},
        {"R", 26}, {"RMB", 27}, {"Tab", 28}, {"T", 29}, {"M", 30},
        {"Y", 31}, {"V", 32}, {"G", 33}, {"H", 34}, {"PageUp", 35}, {"PageDown", 36},
        {"F", 37}, {"P", 38}, {"Period", 39}
    };
    const auto it = keys.find(std::string(name));
    return it == keys.end() ? 0 : it->second;
}
static int resolve_without_shortcut(std::string_view name) {
    return name == "F1" ? 0 : resolve(name);
}

static size_t action(std::string_view id) {
    for (size_t i = 0; i < actions().size(); ++i) if (actions()[i].id == id) return i;
    std::cerr << "Missing action " << id << '\n'; std::exit(1);
}

int main() {
    const auto& list = actions();
    check(list.size() == 43, "complete action catalog");
    for (size_t i = 0; i < list.size(); ++i) {
        check(!list[i].id.empty() && !list[i].name.empty() && !list[i].setting.empty(), "catalog fields");
        for (size_t j = 0; j < i; ++j) {
            check(list[i].id != list[j].id, "unique IDs");
            check(list[i].setting != list[j].setting, "unique settings");
        }
    }
    check(list.front().id == "drive.accelerate" && list.back().id == "extra.r5", "stable group order");
    check(list[action("drive.nitro")].defaults == "Shift,X,LMB", "full default list");
    check(list[action("drive.camera_1")].setting == "kb_drive_camera_1_keys", "camera uses own setting");
    check(list[action("drive.special")].name == "Special Ability" &&
          list[action("drive.special")].setting == "kb_drive_special" &&
          list[action("drive.special")].defaults == "F" &&
          list[action("drive.special")].group == Group::Driving &&
          list[action("drive.special")].contexts == Road &&
          !list[action("drive.special")].required, "special ability row");
    check(action("drive.special") + 1 == action("menu.up") &&
          action("drive.popup_back") + 1 == action("drive.special"),
          "special ability is the last driving row");
    // The radio's keys press the game's own music actions: on the road only, on keys no other row has.
    for (const auto& [id, key] : {std::pair{"drive.music_next", "Period"},
                                  std::pair{"drive.music_pause", "P"}}) {
        const auto& row = list[action(id)];
        check(row.defaults == key && row.group == Group::Driving && row.contexts == Road && !row.required, "music row");
        for (const auto& other : list)
            if (other.id != row.id)
                for (const auto& used : split(other.defaults)) check(used != key, "music key is free");
    }
    check(list[action("menu.accept")].required, "accept required");
    check(!list[action("drive.nitro")].required, "driving action not required");
    constexpr std::array<std::string_view, 14> mapper_settings = {
        "kb_ui_accept", "kb_ui_back", "kb_ui_x", "kb_ui_y", "kb_ui_lb", "kb_ui_rb",
        "kb_ui_lt", "kb_ui_rt", "kb_ui_up", "kb_ui_down", "kb_ui_left", "kb_ui_right",
        "kb_ui_select", "kb_ui_start"};
    check(menu_mapper_order_matches(mapper_settings), "mapper settings match binding order");
    check(kMenuMapperKeyCapacity == 34, "mapper has 34 keyboard slots");
    constexpr std::array<size_t, 14> expected_order = {29, 30, 31, 32, 33, 34, 35, 36, 25, 26, 27, 28, 37, 38};
    for (size_t boundary = 0; boundary < expected_order.size(); ++boundary) {
        auto at_boundary = defaults();
        for (size_t i : expected_order) at_boundary[i].clear();
        const size_t target = expected_order[boundary];
        const size_t filler = boundary ? expected_order[boundary - 1] : target;
        for (int j = 0; j < 33; ++j) at_boundary[filler] += (j ? ",X" : "X");
        if (boundary) at_boundary[target] = "W";
        else at_boundary[target] += ",W";
        check(usable_mapped_menu_action(at_boundary, target, resolve) == (boundary ? 1u : 34u),
              "key at every mapper boundary fits at capacity");
    }
    for (size_t boundary = 0; boundary + 1 < expected_order.size(); ++boundary) {
        auto adjacent = defaults();
        for (size_t i : expected_order) adjacent[i].clear();
        const size_t first = expected_order[boundary], second = expected_order[boundary + 1];
        for (int j = 0; j < 33; ++j) adjacent[first] += (j ? ",X" : "X");
        adjacent[second] = "W";
        check(usable_mapped_menu_action(adjacent, second, resolve) == 1,
              "every adjacent mapper pair retains the later key at capacity");
        adjacent[first] += ",X";
        check(usable_mapped_menu_action(adjacent, second, resolve) == 0,
              "every adjacent mapper pair displaces the later key when full");
        size_t next_required = boundary + 1;
        while (next_required < expected_order.size() && !list[expected_order[next_required]].required) ++next_required;
        check(next_required < expected_order.size(), "each boundary has a following required action");
        auto at_boundary = defaults();
        for (size_t i : expected_order) at_boundary[i].clear();
        const size_t filler = expected_order[boundary];
        const size_t required = expected_order[next_required];
        for (int j = 0; j < 33; ++j) at_boundary[filler] += (j ? ",X" : "X");
        at_boundary[required] = "W";
        check(usable_mapped_menu_action(at_boundary, required, resolve) == 1,
              "required key fits at each preceding action boundary");
        check(edit(at_boundary, filler, 33, "X", Choice::Ask, resolve).status == Status::Required,
              "adding at each boundary cannot push the last required key out");
    }

    auto shortcut_capacity = defaults();
    for (size_t i : expected_order) shortcut_capacity[i].clear();
    for (int i = 0; i < 32; ++i) shortcut_capacity[expected_order[0]] += (i ? ",X" : "X");
    shortcut_capacity[expected_order[0]] += ",F1";
    shortcut_capacity[expected_order[1]] = "W";
    check(usable_mapped_menu_action(shortcut_capacity, expected_order[1], resolve_without_shortcut, resolve) == 1,
          "shortcut consumes a mapper slot while not being usable");
    check(edit(shortcut_capacity, expected_order[0], 33, "X", Choice::Ask,
               resolve_without_shortcut, resolve).status == Status::Required,
          "shortcut slot prevents displacing the last required key");

    auto values = defaults();
    const auto nitro = action("drive.nitro"), gas = action("drive.accelerate");
    values[nitro] = " Shift ,Unknown,,Mouse1,Future ";
    auto before = values;
    check(slot_count(values[nitro]) == 5 && slot(values[nitro], 2).empty(), "empty and extra slots visible");
    check(edit(values, nitro, 1, "F1", Choice::Ask, resolve).status == Status::Applied, "edit one slot");
    check(values[nitro] == " Shift ,F1,,Mouse1,Future ", "preserve other tokens verbatim");
    check(edit(values, nitro, 7, "F2", Choice::Ask, resolve).status == Status::Applied, "append slot");
    check(values[nitro] == " Shift ,F1,,Mouse1,Future ,,,F2", "preserve empty slots when extending");
    values = before;
    check(edit(values, nitro, 0, "", Choice::Ask, resolve).status == Status::Applied, "clear slot");
    check(values[nitro] == ",Unknown,,Mouse1,Future ", "clear leaves overflow untouched");
    values[nitro] = "W,Up";
    check(edit(values, nitro, 2, "", Choice::Ask, resolve).status == Status::Applied && values[nitro] == "W,Up",
          "clearing an uncreated extra slot does not add an empty token");
    values[nitro].clear();
    check(edit(values, nitro, 1, "", Choice::Ask, resolve).status == Status::Applied && values[nitro].empty(),
          "clearing an uncreated visible slot does not add an empty token");

    values = defaults();
    const auto brake = action("drive.brake"), menu_up = action("menu.up"), accept = action("menu.accept");
    const auto special = action("drive.special");
    check(edit(values, special, 0, "W", Choice::Ask, resolve).status == Status::Conflict,
          "special ability shares the road context with driving keys");
    values = defaults();
    check(edit(values, special, 0, "F1", Choice::Ask, resolve).status == Status::Applied &&
          values[special] == "F1", "special ability key can be edited");
    check(edit(values, brake, 0, "W", Choice::Ask, resolve).status == Status::Conflict, "same-context conflict");
    before = values;
    check(edit(values, brake, 0, "W", Choice::Cancel, resolve).status == Status::Cancelled && values == before, "cancel atomic");
    check(edit(values, brake, 0, "W", Choice::KeepBoth, resolve).status == Status::Applied && values[gas] == "W,Up", "keep both");
    values = defaults();
    check(edit(values, brake, 0, "W", Choice::Replace, resolve).status == Status::Applied && values[gas] == ",Up", "replace only matching slot");
    values = defaults();
    check(edit(values, menu_up, 0, "W", Choice::Ask, resolve).status == Status::Applied, "separate contexts share keys");
    values = defaults();
    check(edit(values, accept, 0, "Escape", Choice::Ask, resolve).status == Status::Conflict,
          "start and menu actions can overlap before entering the game");
    values[gas] = "Mouse1,Up";
    check(edit(values, brake, 0, "LMB", Choice::Ask, resolve).status == Status::Conflict, "aliases conflict by key identity");
    values = defaults();
    values[accept] = "Return,Unsupported";
    const auto back = action("menu.back");
    before = values;
    check(edit(values, back, 0, "Return", Choice::Replace, resolve).status == Status::Required && values == before, "replace protects last usable required key");
    check(edit(values, accept, 0, "", Choice::Ask, resolve).status == Status::Required && values == before, "clear protects last usable required key");
    check(edit(values, accept, 1, "F1", Choice::Ask, resolve).status == Status::Applied, "repair unusable required slot");

    values = defaults();
    const auto l4 = action("extra.l4");
    values[l4] = "F1";
    before = values;
    check(edit(values, gas, 0, "F1", Choice::KeepBoth, resolve).status == Status::Intercepted && values == before, "intercepted key cannot keep both");
    check(edit(values, gas, 0, "F1", Choice::Replace, resolve).status == Status::Applied && values[l4].empty(), "replace intercepted key");
    values[l4] = "F1";
    check(reset_keyboard(values, resolve, false).status == Status::Applied, "reset without interception");
    check(values[nitro] == "Shift,X,LMB" && values[l4] == "F1", "keyboard reset leaves extra buttons alone");
    values[l4] = "W";
    before = values;
    check(reset_keyboard(values, resolve, false).status == Status::Conflict && values == before, "reset warns about intercepted default");
    check(reset_keyboard(values, resolve, true).status == Status::Applied && values[l4] == "W", "confirmed reset preserves interceptor");
    std::array<std::string, 5> camera_views = {"0", "0", "0", "0", "0"};
    before = values;
    check(reset_keyboard(values, camera_views, resolve, false).status == Status::Conflict && values == before && camera_views[0] == "0",
          "cancelled reset leaves camera views unchanged");
    check(reset_keyboard(values, camera_views, resolve, true).status == Status::Applied &&
          camera_views == std::array<std::string, 5>{"4", "0", "3", "2", "1"}, "reset restores camera views");
    reset_extra(values);
    check(values[l4].empty(), "extra buttons reset separately");
    values = defaults();
    values[accept] = "Return,F1";
    values[l4] = "F1";
    before = values;
    check(edit(values, accept, 0, "", Choice::Ask, resolve).status == Status::Required && values == before,
          "intercepted key is not a usable required binding");
    check(capture("Escape", false) == Capture::Cancel && capture("Backspace", false) == Capture::Clear, "capture controls");
    check(capture("Escape", true) == Capture::Bind && capture("Backspace", true) == Capture::Bind, "explicit special-key choice");
    check(capture("F1", false) == Capture::Bind, "ordinary key captured");
    {
        // A radio row nobody has set gives way to a key the player already uses.
        const size_t next = action("drive.music_next"), pause = action("drive.music_pause");
        const size_t horn = action("drive.horn"), r4 = action("extra.r4");
        std::vector<bool> never_set(actions().size(), false);
        never_set[next] = never_set[pause] = true;
        auto apply = [&](Values& v) {
            const auto changes = radio_default_changes(v, never_set, resolve);
            for (const auto& [i, value] : changes) v[i] = value;
            return changes.size();
        };
        Values v = defaults();
        check(apply(v) == 0, "free radio keys keep their defaults");
        v[horn] = "G,P";
        check(apply(v) == 1 && v[pause].empty() && v[next] == "Period" && v[horn] == "G,P", "another driving row holds the key");
        check(apply(v) == 0, "stepping back settles");
        v[horn] = "G";
        check(apply(v) == 1 && v[pause] == "P", "the default comes back once the other row is cleared");
        v[r4] = "Period";
        check(apply(v) == 1 && v[next].empty() && v[pause] == "P" && v[r4] == "Period", "an extra button holds the key");
        v = defaults();
        v[action("menu.accept")] = "Return,P";
        check(apply(v) == 0, "a menu key does not take a road key");
        v = defaults();
        v[horn] = "P";
        never_set[pause] = false;
        check(apply(v) == 0 && v[pause] == "P", "a saved radio row stays as it is");
        v[pause].clear();
        v[horn] = "G";
        check(apply(v) == 0 && v[pause].empty(), "a radio row the player cleared stays empty");
    }
    {
        // Which radio rows a keyboard page save has to write.
        const size_t next = action("drive.music_next"), pause = action("drive.music_pause"), horn = action("drive.horn");
        std::vector<bool> edited(actions().size(), false);
        Values v = defaults();
        check(radio_rows_to_keep(v, edited, resolve).empty(), "untouched radio rows are not written");
        check(edit(v, horn, 1, "P", Choice::KeepBoth, resolve).status == Status::Applied && v[pause] == "P", "keep both");
        check(radio_rows_to_keep(v, edited, resolve) == std::vector<size_t>{pause}, "a shared default is written");
        v = defaults();
        edited[next] = true;
        v[next].clear();
        check(radio_rows_to_keep(v, edited, resolve) == std::vector<size_t>{next}, "an edited radio row is written");
    }
    std::cout << checks << " checks passed\n";
}
