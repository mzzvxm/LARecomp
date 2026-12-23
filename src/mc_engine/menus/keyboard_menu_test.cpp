#include "keyboard_menu.h"
#include "keyboard_capture.h"
#include "../input/key_names.h"

#include <cstdio>
#include <cstdlib>
#include <map>

using namespace larecomp::keyboard_menu;
using namespace larecomp::bindings;

static int checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

static int resolve(std::string_view key) {
    if (key == "W") return 1;
    if (key == "Up") return 2;
    if (key == "S") return 3;
    if (key == "X") return 4;
    if (key == "Escape") return 5;
    if (key == "Backspace") return 6;
    if (key == "LMB") return 7;
    if (key == "P") return 8;
    return 0;
}

static int resolve_catalog(std::string_view key) {
    if (key == "mousewheeldown") return 10;
    for (const auto& item : key_names()) if (item.name == key) return item.id;
    return 0;
}

static int resolve_none(std::string_view) { return 0; }

int main() {
    CaptureGate gate;
    CHECK(!gate.event(27, true, false));
    gate.finish();
    CHECK(!gate.event(27, false, false)); // closing without capture must pass the release
    CHECK(!gate.event(13, true, false));  // opening key
    gate.begin();
    CHECK(gate.event(13, true, true));    // repeat cannot be captured
    CHECK(gate.event(80, true, false));    // wait until opener is released
    CHECK(gate.take() == 0);
    CHECK(gate.event(80, false, false));
    CHECK(gate.event(13, false, false));
    CHECK(gate.event(80, true, false));
    CHECK(gate.take() == 80);
    gate.finish();
    CHECK(gate.event(80, false, false));   // captured release cannot navigate
    CHECK(!gate.event(80, true, false));
    gate.event(80, false, false);
    gate.begin();
    CHECK(gate.event(80, true, false));
    gate.finish_with([&] { CHECK(gate.event(80, false, false)); });
    CHECK(!gate.active());
    CHECK(!gate.event(81, true, false));
    CHECK(!gate.event(81, false, false));
    gate.begin();
    CHECK(gate.event(80, true, false));
    CHECK(gate.event_with(80, false, false, [&] { gate.finish(); }));
    CHECK(!gate.active());
    // If finish wins before a new press, both edges reach the menu.
    gate.begin();
    gate.finish_with([&] {
        CHECK(!gate.event(81, true, false));
        CHECK(!gate.event(81, false, false));
    });
    CHECK(!gate.active());
    gate.begin();
    CHECK(gate.event(18, true, false));
    CHECK(gate.take() == 0); // Alt alone is only captured on release
    CHECK(gate.event(9, true, false));
    CHECK(gate.take() == 0);
    gate.focus_lost();
    CHECK(gate.take() == -1);
    gate.finish();
    gate.begin();
    CHECK(gate.event(18, true, false));
    CHECK(gate.take() == 0);
    CHECK(gate.event(18, false, false));
    CHECK(gate.take() == 18);
    gate.finish();
    gate.begin();
    CHECK(gate.event(18, true, false));
    CHECK(gate.event(80, true, false));
    CHECK(gate.event(80, false, false));
    CHECK(gate.event(18, false, false));
    CHECK(gate.take() == 0);
    gate.finish();
    gate.begin();
    gate.focus_lost();
    CHECK(gate.take() == -1);
    gate.finish();
    CHECK(!gate.event(80, true, false));
    gate.event(80, false, false);

    auto values = defaults();
    // This resolver intentionally knows just the keys used below.
    for (auto& value : values) value.clear();
    values[0] = "W,Up,Odd Token,,X";
    values[1] = "S";
    values[25] = "Up,W";
    values[29] = "Escape,Backspace";
    std::array<std::string, 5> views{"4", "0", "3", "2", "1"};
    Controller c(values, views, resolve);

    CHECK(c.slot_text(0, 0) == "W");
    CHECK(c.slot_text(0, 1) == "Up");
    CHECK(c.more(0) == 3);
    CHECK(c.slot_text(0, 2) == "Odd Token (unsupported)");
    CHECK(c.slot_compact(0, 2, 12) == "Odd Token?");
    const auto cells = c.row_cells(0);
    CHECK(cells.action == "Accelerate +3 more");
    CHECK(cells.first == "W");
    CHECK(cells.second == "Up");
    const auto long_label = c.row_cells(1);
    CHECK(long_label.action == "Brake / Reverse");
    CHECK(long_label.first == "S" && long_label.second == "Unbound");
    {
        auto long_values = values;
        long_values[0] = "PrintScreen,NumpadSlash";
        long_values[1] = "WheelDown,,W";
        long_values[2] = "W,Up,W";
        long_values[3] = "W,Up";
        for (int i = 0; i < 100; ++i) long_values[3] += ",W";
        Controller long_cells(long_values, views, resolve);
        const auto names = long_cells.row_cells(0);
        CHECK(names.first.size() <= 10);
        CHECK(names.second.size() <= 9);
        const auto empty_with_extra = long_cells.row_cells(1);
        CHECK(empty_with_extra.second == "Unbound");
        CHECK(empty_with_extra.second.size() <= 9);
        CHECK(empty_with_extra.action.find("+1 more") != std::string::npos);
        const auto up_with_extra = long_cells.row_cells(2);
        CHECK(up_with_extra.second == "Up");
        CHECK(up_with_extra.second.size() <= 9);
        CHECK(up_with_extra.action.find("+1 more") != std::string::npos);
        const auto many = long_cells.row_cells(3);
        CHECK(many.action.size() <= 27);
        CHECK(many.action.find("+100 more") != std::string::npos);
        CHECK(many.second == "Up");
    }
    {
        auto long_values = values;
        long_values[0] = "PrintScreen,NumpadSlash";
        long_values[1] = "NumpadStar,ScrollLock";
        long_values[2] = "NumpadMinus,NumpadPlus";
        long_values[3] = "MouseWheelDown,NumpadEnter";
        Controller names(long_values, views, resolve_catalog);
        CHECK(names.slot_compact(0, 0, 20) == "PrintScreen");
        CHECK(names.row_cells(0).first == "PrtSc");
        CHECK(names.row_cells(0).second == "Num /");
        CHECK(names.row_cells(1).first == "NumpadStar");
        CHECK(names.row_cells(1).second == "ScrLk");
        CHECK(names.row_cells(2).first == "Num -");
        CHECK(names.row_cells(2).second == "Num +");
        CHECK(names.row_cells(3).first == "Wheel Dn");
        CHECK(names.row_cells(3).second == "Num Ent");
        CHECK(names.slot_compact(1, 0, 9) == "Num *");
        long_values[0] = "Control+NumpadSlash,Control+W";
        Controller combination(long_values, views, resolve_catalog);
        CHECK(combination.slot_compact(0, 0, 9) == "Num /");
        CHECK(combination.slot_compact(0, 1, 8) == "W");
        long_values[0] = "mousewheeldown";
        Controller mouse_alias(long_values, views, resolve_catalog);
        CHECK(mouse_alias.slot_compact(0, 0, 9) == "Wheel Dn");
        std::map<std::string, int> seen;
        for (const auto& key : key_names()) {
            long_values[0] = key.name;
            Controller one(long_values, views, resolve_catalog);
            const auto label = one.slot_compact(0, 0, 8);
            CHECK(!label.empty() && label != "?" && label.size() <= 8);
            const auto [it, inserted] = seen.emplace(label, key.id);
            CHECK(inserted || it->second == key.id);
        }
        std::map<std::string, int> unsupported_seen;
        for (const auto& key : key_names()) {
            long_values[0] = "W," + key.name;
            Controller one(long_values, views, resolve_none);
            const auto label = one.row_cells(0).second;
            CHECK(label.size() <= 8 && label != "(?)" && !label.empty());
            const auto [it, inserted] = unsupported_seen.emplace(label, key.id);
            CHECK(inserted || it->second == key.id);
        }
        long_values[0] = "W,Backspace";
        long_values[1] = "W,WheelDown";
        long_values[2] = "W,Semicolon";
        long_values[3] = "W,Backslash";
        Controller narrow(long_values, views, resolve_catalog);
        CHECK(narrow.row_cells(0).second == "Bksp");
        CHECK(narrow.row_cells(1).second == "Wheel Dn");
        CHECK(narrow.row_cells(2).second == "Semicol");
        CHECK(narrow.row_cells(3).second == "Bkslash");
    }
    CHECK(c.slot_compact(2, 0, 4) == "?");
    CHECK(c.row_cells(0, "A very long action name that cannot fit").action == "A very long acti... +3 more");
    CHECK(utf8_prefix("a\xC3\xA9z", 2) == 1);
    CHECK(c.slot_text(0, 3) == "Unbound");
    c.expand(0);
    CHECK(c.screen() == Screen::ExtraSlots);
    CHECK(c.extra_count() == 3);
    c.begin_capture(0, 4);
    CHECK(c.screen() == Screen::Capture);
    CHECK(c.input("Escape", false) == Status::Cancelled);
    CHECK(c.values()[0] == "W,Up,Odd Token,,X");
    CHECK(c.screen() == Screen::ExtraSlots);
    c.begin_capture(0, 2);
    CHECK(c.input("P", false) == Status::Applied);
    CHECK(c.values()[0] == "W,Up,P,,X");
    c.open_slots(1);
    c.begin_capture(1, 0);
    c.choose_special(false);
    c.dismiss();
    CHECK(c.screen() == Screen::Slots);
    c.begin_capture(1, 0);
    c.choose_special();
    c.dismiss();
    CHECK(c.screen() == Screen::Capture);
    CHECK(c.input("W", false) == Status::Conflict);
    c.dismiss();
    CHECK(c.screen() == Screen::Slots);
    CHECK(c.add_position(1) == 1);
    CHECK(c.add_position(2) == 0);
    CHECK(c.dirty());
    c.saved(false);
    CHECK(c.screen() == Screen::SaveError);
    CHECK(c.dirty());
    c.dismiss();
    c.saved(true);
    CHECK(!c.dirty());

    c.begin_capture(1, 0);
    CHECK(c.input("W", false) == Status::Conflict);
    CHECK(c.screen() == Screen::Conflict);
    CHECK(c.conflicts().size() == 1);
    CHECK(c.resolve_conflict(Choice::Cancel) == Status::Cancelled);
    CHECK(c.values()[1] == "S");
    c.begin_capture(1, 0);
    CHECK(c.input("W", false) == Status::Conflict);
    CHECK(c.resolve_conflict(Choice::Replace) == Status::Applied);
    CHECK(c.values()[0] == ",Up,P,,X");
    CHECK(c.values()[1] == "W");
    CHECK(c.values()[25] == "Up,W"); // road and menu cannot fire together

    c.begin_capture(29, 0);
    CHECK(c.input("Backspace", false) == Status::Applied);
    c.begin_capture(29, 1);
    CHECK(c.input("Backspace", false) == Status::Required);
    CHECK(c.screen() == Screen::Required);
    CHECK(c.values()[29] == ",Backspace");
    c.dismiss();
    c.begin_capture(1, 1);
    c.choose_special();
    CHECK(c.screen() == Screen::ChooseSpecial);
    CHECK(c.input("Escape", true) == Status::Applied);
    CHECK(c.values()[1] == "W,Escape");

    c.ask_reset_keyboard();
    CHECK(c.screen() == Screen::ResetKeyboard);
    CHECK(c.confirm_reset(false) == Status::Cancelled);
    c.ask_reset_extra();
    CHECK(c.screen() == Screen::ResetExtra);
    CHECK(c.confirm_reset(true) == Status::Applied);
    CHECK(c.values()[0] == ",Up,P,,X");
    auto intercepted = defaults();
    intercepted[39] = "W";
    Controller warning(intercepted, views, resolve);
    warning.ask_reset_keyboard();
    CHECK(warning.confirm_reset(true) == Status::Conflict);
    CHECK(warning.screen() == Screen::ResetWarning);
    CHECK(warning.reset_warning() == std::make_pair(std::string("W"), std::string("L4")));
    CHECK(warning.confirm_reset(false) == Status::Cancelled);
    CHECK(warning.values()[39] == "W");
    warning.begin_capture(0, 0);
    CHECK(warning.input("W", false) == Status::Conflict);
    CHECK(warning.intercepted());
    CHECK(warning.interceptor_name() == "L4");
    CHECK(warning.resolve_conflict(Choice::KeepBoth) == Status::Intercepted);
    CHECK(warning.screen() == Screen::Conflict);
    CHECK(warning.resolve_conflict(Choice::Replace) == Status::Applied);
    CHECK(warning.values()[39].empty());

    auto full = defaults();
    for (size_t i = 25; i <= 38; ++i) full[i].clear();
    for (int i = 0; i < 28; ++i) full[29] += (i ? ",P" : "P");
    full[30] = "Escape";
    full[25] = "Up";
    full[26] = "S";
    full[27] = "W";
    full[28] = "X";
    full[38] = "Backspace";
    Controller capacity(full, views, resolve);
    capacity.begin_capture(29, 28);
    CHECK(capacity.input("P", false) == Status::Required);
    CHECK(capacity.values() == full);
    CHECK(capacity.screen() == Screen::Required);
    std::printf("keyboard menu: %d checks passed\n", checks);
}
