#include "keyboard_menu.h"
#include "keyboard_capture.h"
#include "keyboard_save_filter.h"
#include "restart_watch.h"
#include "../input/kbm_input.h"
#include "../input/key_names.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

static int checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

#include "../input/camera_startup_migration_test.h"

namespace rex {
int ParseVirtualKey(std::string_view s) {
    for (const auto& name : larecomp::bindings::key_names())
        if (!name.case_insensitive && name.name == s) return name.id;
    return 0;
}
}
static int unmappable_key = 0;
static int shortcut_key = 0;
static std::map<uint32_t, uint32_t> guest_words;
static std::set<std::string> kept_cvars;
namespace larecomp {
void NoteKeptCvar(std::string_view name) { kept_cvars.emplace(name); }
}
namespace larecomp::keyboard {
void ReleaseKeysForCapture() {}
static int radio_step_backs = 0;
void StepBackRadioKeys() { ++radio_step_backs; }
bool KeyHasGameScancode(int key) { return key != unmappable_key; }
bool KeyIsUiShortcut(int key) { return key == shortcut_key; }
}
namespace larecomp::ui {
struct FormHandler {
    bool (*accept)(uint32_t, int) = nullptr;
    bool (*cancel)(uint32_t) = nullptr;
    void (*closed)(uint32_t) = nullptr;
    bool (*key)(uint32_t, uint32_t) = nullptr;
};
static std::map<uint32_t, bool> opened;
static std::map<uint32_t, uint32_t> rendered_row;
static std::map<uint32_t, uint32_t> table_source;
static std::map<uint32_t, int> row_count;
static uint32_t next_form = 50000;
uint32_t CreateListForm(const char*, const char*, int, const FormHandler&, int) { return next_form += 1000; }
bool AddFormRow(uint32_t, uint32_t) { return true; }
bool SetFormTable(uint32_t form, uint32_t source, const char*, int columns) {
    if (columns != 3) return false;
    table_source[form] = source;
    return true;
}
uint32_t FormList(uint32_t form) { return form; }
bool FormIsOpen(uint32_t form) { return opened[form]; }
void RefreshFormList(uint32_t form) { if (opened[form]) rendered_row[form] = guest_words[form + 184]; }
bool SetFormRowCount(uint32_t form, int count) { row_count[form] = count; return true; }
void RefreshFormDescription(uint32_t) {}
void OpenForm(uint32_t form, uint32_t) { opened[form] = true; RefreshFormList(form); }
void CloseForm(uint32_t form) { opened[form] = false; }
}

static std::array<uint8_t, 200000> guest{};
static std::map<std::string, std::string> cvars;
static std::map<std::string, std::string> saved_cvars;
static std::map<std::string, std::string> texts;
static std::atomic<bool> g_settings_saved{true};
static bool can_save = true;
static bool dirty_during_save = false;
static std::string refused_setting;
static std::string refused_value;
static std::string refused_second_setting;
static std::string refused_second_value;
static int saves = 0;
static int default_saves = 0, overlay_saves = 0;
static std::filesystem::path last_overlay_path;
static std::string held_value, saved_held;
static bool close_during_keyboard_set = false;
static thread_local bool close_thread = false;
static std::atomic<int> close_thread_sets{0};
static std::atomic<bool> pause_keyboard_set{false}, keyboard_set_entered{false}, release_keyboard_set{false};
static larecomp::keyboard_menu::RestartWatches test_restart_watches;
static std::atomic<int> save_timeout_warnings{0};
void PauseMenuSavePendingSettings();
static uint32_t next_guest = 1000;
constexpr uint32_t kGuestMallocFn = 1, kLabelRowCtorFn = 2, kSetRowLabelFn = 3, kRowObjectSize = 240, kStrListVtable = 4;
uint8_t* GetMembase() { return guest.data(); }
void EnsureStringTableText(const char* key, const char* value) { texts[key] = value; }
uint32_t AllocGuestString(const char*) { return next_guest += 256; }
uint32_t CallGuestFn1(uint32_t, uint32_t bytes) { const uint32_t p = next_guest; next_guest += std::max(256u, (bytes + 15u) & ~15u); return p; }
uint32_t CallGuestFn2(uint32_t, uint32_t, uint32_t) { return 0; }
uint32_t CallGuestFn3(uint32_t, uint32_t, uint32_t, uint32_t) { return 0; }
void WriteGuestBE32(uint32_t address, uint32_t value) { guest_words[address] = value; }
std::string CvarGet(const char* name) { return cvars[name]; }
bool CvarSet(const char* name, const char* value) {
    test_restart_watches.Note(name, [](const char*) { return std::string{}; });
    if (close_thread) ++close_thread_sets;
    if (pause_keyboard_set.exchange(false)) {
        keyboard_set_entered.store(true);
        while (!release_keyboard_set.load()) std::this_thread::yield();
    }
    if (close_during_keyboard_set) {
        close_during_keyboard_set = false;
        std::thread close([] { close_thread = true; PauseMenuSavePendingSettings(); });
        close.join();
    }
    if (refused_setting == name && (refused_value.empty() || refused_value == value)) return false;
    if (refused_second_setting == name && refused_second_value == value) return false;
    cvars[name] = value;
    return true;
}
static bool StoreSettings(bool exclude_keyboard) {
    ++saves;
    if (can_save) {
        if (!exclude_keyboard) saved_cvars = cvars;
        else for (const auto& [name, value] : cvars)
            if (!larecomp::keyboard_menu::IsKeyboardSetting(name)) saved_cvars[name] = value;
    }
    if (dirty_during_save) g_settings_saved.store(false);
    return can_save;
}
bool SaveSettingsNow(bool exclude_keyboard = false) {
    ++default_saves;
    const bool result = StoreSettings(exclude_keyboard);
    if (result) saved_held = held_value;
    return result;
}
bool SaveSettingsAtPath(const std::filesystem::path& path, bool exclude_keyboard = false) {
    ++overlay_saves;
    last_overlay_path = path;
    const bool result = StoreSettings(exclude_keyboard);
    if (result) saved_held = held_value;
    return result;
}
bool SaveOverlaySettingsNow(const std::filesystem::path& path, bool exclude_keyboard) {
    ++overlay_saves;
    last_overlay_path = path;
    return StoreSettings(exclude_keyboard);
}

#include "keyboard_menu_native.inc"
#define MC_WARN(...) (++save_timeout_warnings)
#include "keyboard_menu_exit.inc"
#undef MC_WARN

int main() {
    camera_startup_test::run();
    for (const auto& action : kb::actions()) CHECK(km::IsKeyboardSetting(action.setting));
    for (const char* view : km::kViewSettings) CHECK(km::IsKeyboardSetting(view));
    CHECK(!km::IsKeyboardSetting("other_setting"));
    const auto filter = km::KeyboardSettingExclusion(true);
    CHECK(filter && filter("kb_drive_gas") && filter("kb_drive_camera_1_view"));
    CHECK(!filter("other_setting") && km::KeyboardSettingExclusion(false) == nullptr);
    for (const auto& action : kb::actions()) cvars[std::string(action.setting)] = action.defaults;
    for (size_t i = 0; i < kKeyboardViewSettings.size(); ++i) cvars[kKeyboardViewSettings[i]] = std::to_string(kb::actions()[10 + i].camera_view);
    cvars["kb_drive_camera_keys"] = "Unknown,3,,1";
    cvars["kb_drive_camera_views"] = "9,,4";
    CHECK(KeyboardPageOpen(42));
    CHECK(guest_words[larecomp::ui::FormList(g_keyboard_page.form) + 184] == 1);
    CHECK(larecomp::ui::rendered_row[g_keyboard_page.form] == 1);
    CHECK(!km::capture_gate().event(27, true, false));
    KeyboardPageClosed(0);
    CHECK(!km::capture_gate().event(27, false, false));
    larecomp::ui::opened[g_keyboard_page.form] = false;
    CHECK(KeyboardPageOpen(42));
    CHECK(g_keyboard_page.rows.size() == 49);
    const uint32_t source = larecomp::ui::table_source[g_keyboard_page.form];
    CHECK(source && guest_words[source] == kStrListVtable);
    CHECK(guest_words[source + 8] == 49 && guest_words[source + 12] == 3);
    CHECK(saves == 0);
    CHECK(cvars["kb_drive_camera_keys"] == "Unknown,3,,1");
    size_t accelerate = 0, nitro = 0, brake = 0, legacy = 0, back = 0, extra = 0, popup = 0, reset = 0, menu_x = 0,
           special = 0;
    for (size_t i = 0; i < g_keyboard_page.rows.size(); ++i) {
        const auto& r = g_keyboard_page.rows[i];
        if (r.kind == KeyboardRow::Kind::Action && r.action == 0) accelerate = i;
        if (r.kind == KeyboardRow::Kind::Action && r.action == 6) nitro = i;
        if (r.kind == KeyboardRow::Kind::Action && r.action == 1) brake = i;
        if (r.kind == KeyboardRow::Kind::Action && r.action == 30) back = i;
        if (r.kind == KeyboardRow::Kind::Action && r.action == 31) menu_x = i;
        if (r.kind == KeyboardRow::Kind::Action && r.action == 39) extra = i;
        if (r.kind == KeyboardRow::Kind::Action && r.action == 22) popup = i;
        if (r.kind == KeyboardRow::Kind::Action && kb::actions()[r.action].id == "drive.special") special = i;
        if (r.kind == KeyboardRow::Kind::Legacy) legacy = i;
        if (r.kind == KeyboardRow::Kind::Reset) reset = i;
    }
    CHECK(texts[g_keyboard_page.rows[accelerate].key] == "Accelerate");
    CHECK(texts[g_keyboard_page.rows[accelerate].column_key[0]] == "W");
    CHECK(texts[g_keyboard_page.rows[accelerate].column_key[1]] == "Up");
    CHECK(texts[g_keyboard_page.rows[special].key] == "Special Ability");
    CHECK(texts[g_keyboard_page.rows[special].column_key[0]] == "F");
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(menu_x)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    KeyboardCaptured("Return", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::Conflict);
    CHECK(larecomp::ui::row_count[g_keyboard_dialog.form] == 3);
    CHECK(texts[g_keyboard_dialog.description_key].find("Accept.") != std::string::npos);
    CHECK(KeyboardDialogKey(g_keyboard_dialog.form, '4'));
    CHECK(texts[g_keyboard_dialog.description_key].find("Start / Pause.") != std::string::npos);
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(texts[g_keyboard_page.rows[nitro].key].find("+1 more") != std::string::npos);
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(nitro)));
    CHECK(g_keyboard_menu->screen() == km::Screen::Slots);
    CHECK(texts[g_keyboard_dialog.rows[3].key] == "+1 more");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 3));
    CHECK(g_keyboard_menu->screen() == km::Screen::ExtraSlots);
    CHECK(texts[g_keyboard_dialog.rows[1].key] == "Key 3: LMB");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 12));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(g_keyboard_menu->screen() == km::Screen::ChooseSpecial);
    CHECK(g_keyboard_menu->position() == 2);
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(g_keyboard_menu->screen() == km::Screen::ExtraSlots);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 12));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 2));
    CHECK(kb::slot(cvars["kb_drive_nitro"], 2) == "Backspace");
    KeyboardStartCapture(6, 2);
    KeyboardCaptured("LMB", false);
    CHECK(kb::slot(cvars["kb_drive_nitro"], 2) == "LMB");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 0));
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(brake)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 4));
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(g_keyboard_menu->screen() == km::Screen::Slots);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(km::capture_gate().event(1, true, false));
    KeyboardPageTick();
    CHECK(g_keyboard_pending_mouse == 1);
    CHECK(km::capture_gate().event(1, false, false));
    CHECK(km::capture_gate().event(27, true, false));
    KeyboardPageTick();
    CHECK(g_keyboard_menu->screen() == km::Screen::Slots);
    CHECK(g_keyboard_pending_mouse == 0);
    CHECK(km::capture_gate().event(27, false, false));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    for (int i = 0; i < 20; ++i) KeyboardPageTick();
    CHECK(g_keyboard_menu->screen() == km::Screen::Capture);
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(brake)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(km::capture_gate().event(1, true, false));
    KeyboardPageTick();
    km::capture_gate().focus_lost();
    KeyboardPageTick();
    CHECK(g_keyboard_menu->screen() == km::Screen::Slots);
    CHECK(g_keyboard_pending_mouse == 0);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    for (int i = 0; i < 20; ++i) KeyboardPageTick();
    CHECK(g_keyboard_menu->screen() == km::Screen::Capture);
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(extra)));
    CHECK(g_keyboard_menu->values()[39].empty());
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 3));
    CHECK(g_keyboard_menu->position() == 0);
    KeyboardCaptured("J", false);
    CHECK(cvars["extra_button_l4"] == "J");
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(legacy)));
    CHECK(g_keyboard_legacy);
    CHECK(texts[g_keyboard_dialog.rows[3].key] == "Unknown,3,,1");
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(brake)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(texts[g_keyboard_dialog.rows[2].key] == "Press a key or mouse button");
    CHECK(km::capture_gate().event(0x92, true, false));
    KeyboardPageTick();
    CHECK(texts[g_keyboard_dialog.rows[5].key] == "This key is not available.");
    CHECK(km::capture_gate().event(0x92, false, false));
    unmappable_key = 'P';
    KeyboardCaptured("P", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::Capture);
    CHECK(texts[g_keyboard_dialog.rows[5].key] == "This key is not available.");
    CHECK(cvars["kb_drive_brake"] == "S,Down");
    unmappable_key = 0;
    shortcut_key = 'P';
    KeyboardCaptured("P", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::Capture);
    CHECK(texts[g_keyboard_dialog.rows[5].key] == "This key is not available.");
    shortcut_key = 0;
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(!g_keyboard_unavailable_key && g_keyboard_menu->screen() == km::Screen::Slots);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(texts[g_keyboard_dialog.rows[5].key] != "This key is not available.");
    KeyboardCaptured("W", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::Conflict);
    CHECK(texts[g_keyboard_dialog.rows[0].key] == "Cancel");
    CHECK(texts[g_keyboard_dialog.rows[1].key] == "Replace");
    CHECK(texts[g_keyboard_dialog.rows[2].key] == "Keep both");
    can_save = false;
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    CHECK(g_keyboard_menu->dirty());
    CHECK(cvars["kb_drive_brake"] == "W,Down");
    CHECK(cvars["kb_drive_gas"] == ",Up");
    CHECK(!g_settings_saved.load());
    CHECK(texts[g_keyboard_dialog.rows[1].key] == "Could not save controls. Try again.");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 0));
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    can_save = true;
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 0));
    CHECK(g_keyboard_menu->screen() == km::Screen::Slots);
    CHECK(!g_keyboard_menu->dirty());
    CHECK(g_settings_saved.load());
    CHECK(cvars["kb_drive_camera_keys"] == "Unknown,3,,1");
    refused_setting = "kb_drive_brake";
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 2));
    KeyboardCaptured("O", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    CHECK(cvars["kb_drive_brake"] == "W,Down");
    CHECK(g_keyboard_pending_settings[1]);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 2));
    CHECK(g_keyboard_menu->screen() == km::Screen::Slots);
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardPageCancel(g_keyboard_page.form));
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    refused_setting.clear();
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 0));
    CHECK(cvars["kb_drive_brake"] == "W,O");
    CHECK(!g_keyboard_pending_settings[1]);

    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(back)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    KeyboardCaptured("Backspace", false);
    CHECK(cvars["kb_ui_back"] == ",Backspace");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 2));
    KeyboardCaptured("Backspace", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::Required);
    CHECK(texts[g_keyboard_dialog.rows[1].key] == "Keep at least one key for this action.");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 0));
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));

    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(extra)));
    CHECK(texts[g_keyboard_dialog.rows[10].key] == "Assign the pad button in Customize.");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    KeyboardCaptured("W", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::Conflict);
    CHECK(g_keyboard_menu->intercepted());
    CHECK(texts[g_keyboard_dialog.rows[2].key] == " ");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(cvars["extra_button_l4"] == "W");
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(reset)));
    CHECK(texts[g_keyboard_dialog.rows[0].key] == "Cancel");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(g_keyboard_menu->screen() == km::Screen::ResetWarning);
    CHECK(texts[g_keyboard_dialog.rows[2].key] == "W is used by L4.");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(cvars["kb_drive_gas"] == "W,Up");
    CHECK(cvars["kb_ui_back"] == "Escape,Backspace");
    CHECK(cvars["extra_button_l4"] == "W");

    // The last row of the list saves like any other: an edit, a replaced key and a reset.
    size_t last = 0, before_last = 0, reset_extra = 0;
    for (size_t i = 0; i < g_keyboard_page.rows.size(); ++i) {
        const auto& r = g_keyboard_page.rows[i];
        if (r.kind == KeyboardRow::Kind::Action && r.action == kb::actions().size() - 1) last = i;
        if (r.kind == KeyboardRow::Kind::Action && r.action == kb::actions().size() - 2) before_last = i;
        if (r.kind == KeyboardRow::Kind::ResetExtra) reset_extra = i;
    }
    const auto edit_row = [&](size_t row, const char* key) {
        CHECK(KeyboardPageAccept(g_keyboard_page.form, int(row)));
        CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
        KeyboardCaptured(key, false);
    };
    const std::string last_setting(kb::actions().back().setting);
    const std::string before_last_setting(kb::actions()[kb::actions().size() - 2].setting);
    edit_row(before_last, "K");
    CHECK(cvars[before_last_setting] == "K");
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    edit_row(last, "K");
    CHECK(g_keyboard_menu->screen() == km::Screen::Conflict);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(cvars[last_setting] == "K");
    CHECK(cvars[before_last_setting].empty());
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(reset_extra)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(cvars[last_setting].empty());
    CHECK(cvars["extra_button_l4"].empty());

    // A failed disk write must roll back the live change before the parent closes.
    const auto old_brake = cvars["kb_drive_brake"];
    can_save = false;
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(brake)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    KeyboardCaptured("J", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    larecomp::ui::CloseForm(g_keyboard_page.form);
    KeyboardPageTick();
    CHECK(g_keyboard_menu->dirty() && g_keyboard_menu->screen() == km::Screen::Page);
    CHECK(!larecomp::ui::FormIsOpen(g_keyboard_dialog.form));
    CHECK(KeyboardPageOpen(42));
    CHECK(KeyboardPageCancel(g_keyboard_page.form));
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 3));
    KeyboardPageClosed(0);
    CHECK(KeyboardPageOpen(42));
    CHECK(cvars["kb_drive_brake"] == old_brake);

    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(brake)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    KeyboardCaptured("J", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    CHECK(cvars["kb_drive_brake"] != old_brake);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 3));
    CHECK(cvars["kb_drive_brake"] == old_brake);
    CHECK(!g_keyboard_pending_settings[1]);
    CHECK(g_settings_saved.load());
    const int before_parent_close = saves;
    SaveMenuSettingsIfDirty();
    CHECK(saves == before_parent_close);
    KeyboardPageClosed(0);
    CHECK(KeyboardPageOpen(42));
    CHECK(g_keyboard_menu->values()[1] == old_brake);
    can_save = true;

    // A refused setting also discards the edit and must not require a write.
    refused_setting = "kb_drive_brake";
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(brake)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    KeyboardCaptured("J", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 3));
    CHECK(!larecomp::ui::FormIsOpen(g_keyboard_page.form));
    KeyboardPageClosed(0);
    CHECK(!g_keyboard_menu);
    CHECK(KeyboardPageOpen(42));
    CHECK(g_keyboard_menu->values()[1] == old_brake);
    CHECK(!g_keyboard_pending_settings[1]);
    refused_setting.clear();
    CHECK(!KeyboardPageCancel(g_keyboard_page.form));
    CHECK(cvars["kb_drive_brake"] == old_brake);
    CHECK(!g_keyboard_menu->dirty());
    // If one rollback write fails, retry reapplies every partially restored edit.
    can_save = false;
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(brake)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    KeyboardCaptured("W", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::Conflict);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    refused_setting = "kb_drive_brake";
    refused_value = old_brake;
    refused_second_setting = "kb_drive_gas";
    refused_second_value = ",Up";
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 3));
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    CHECK(g_keyboard_pending_settings[0]);
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 2));
    can_save = true;
    const auto file_before_overlay = saved_cvars;
    cvars["other_setting"] = "changed";
    CHECK(!PauseMenuSaveOverlay({}));
    CHECK(saved_cvars["kb_drive_brake"] == file_before_overlay.at("kb_drive_brake"));
    CHECK(saved_cvars["other_setting"] == "changed");
    const int before_refused_retry = saves;
    // A direct close must not persist the partially restored mixture.
    PauseMenuSavePendingSettings();
    CHECK(saves == before_refused_retry + 1);
    CHECK(saved_cvars["kb_drive_gas"] == file_before_overlay.at("kb_drive_gas"));
    CHECK(saved_cvars["kb_drive_brake"] == file_before_overlay.at("kb_drive_brake"));
    CHECK(saved_cvars["other_setting"] == "changed");
    CHECK(!g_settings_saved.load());
    SaveMenuSettingsIfDirty();
    CHECK(saves == before_refused_retry + 2);
    refused_second_setting.clear();
    refused_second_value.clear();
    SaveMenuSettingsIfDirty();
    CHECK(saved_cvars["kb_drive_gas"] == ",Up");
    CHECK(saved_cvars["kb_drive_brake"] == "W,Down");
    CHECK(g_keyboard_saved_values[0] == ",Up");
    CHECK(g_keyboard_saved_values[1] == "W,Down");
    CHECK(!g_keyboard_menu->dirty());
    refused_setting.clear();
    refused_value.clear();
    CHECK(cvars["kb_drive_gas"] == ",Up");
    CHECK(cvars["kb_drive_brake"] == "W,Down");
    CHECK(!g_keyboard_menu->dirty());
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    // Exercise the real page tick for each mouse capture, including the delayed LMB.
    for (const auto& [id, expected] : {
             std::pair{1, "LMB"}, std::pair{2, "RMB"}, std::pair{4, "MMB"},
             std::pair{5, "MB4"}, std::pair{6, "MB5"},
             std::pair{7, "WheelUp"}, std::pair{10, "WheelDown"}}) {
        CHECK(KeyboardPageAccept(g_keyboard_page.form, int(popup)));
        CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
        CHECK(km::capture_gate().event(id, true, false));
        if (id == 7 || id == 10) CHECK(km::capture_gate().event(id, false, false));
        for (int i = 0; i < 13 && g_keyboard_menu->screen() == km::Screen::Capture; ++i) KeyboardPageTick();
        CHECK(g_keyboard_menu->screen() == km::Screen::Slots || g_keyboard_menu->screen() == km::Screen::Conflict);
        CHECK(g_keyboard_menu->pending_key() == expected);
        if (id != 7 && id != 10) CHECK(km::capture_gate().event(id, false, false));
        if (g_keyboard_menu->screen() == km::Screen::Conflict) CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
        CHECK(g_keyboard_menu->screen() == km::Screen::Slots);
        CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    }
    // A fresh keyboard press travels from the gate through the real page tick
    // into an empty driving slot and the existing save path.
    auto capture_values = kb::defaults();
    capture_values[0] = "W,";
    const auto capture_views = g_keyboard_menu->views();
    g_keyboard_menu = std::make_unique<km::Controller>(std::move(capture_values), capture_views, KeyboardResolve);
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(accelerate)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 2));
    CHECK(km::capture_gate().event('J', true, false));
    KeyboardPageTick();
    CHECK(g_keyboard_menu->screen() == km::Screen::Slots);
    CHECK(cvars["kb_drive_gas"] == "W,J");
    CHECK(km::capture_gate().event('J', false, false));
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    auto many = kb::defaults();
    for (size_t i = 25; i <= 30; ++i) many[i] = "Return";
    const auto views = g_keyboard_menu->views();
    g_keyboard_menu = std::make_unique<km::Controller>(std::move(many), views, KeyboardResolve);
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(menu_x)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    KeyboardCaptured("Return", false);
    CHECK(g_keyboard_menu->conflicts().size() == 7);
    CHECK(larecomp::ui::row_count[g_keyboard_dialog.form] == 3);
    CHECK(texts[g_keyboard_dialog.description_key].find("1/7") != std::string::npos);
    for (int i = 0; i < 6; ++i) CHECK(KeyboardDialogKey(g_keyboard_dialog.form, '4'));
    CHECK(texts[g_keyboard_dialog.description_key].find("7/7") != std::string::npos);
    CHECK(KeyboardDialogKey(g_keyboard_dialog.form, '3'));
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    CHECK(KeyboardDialogCancel(g_keyboard_dialog.form));
    // List pagination retains its selected navigation row.
    auto paged = kb::defaults();
    paged[6] = "Shift,X,LMB,A,B,C,D,E,F,G,H,I,J";
    g_keyboard_menu = std::make_unique<km::Controller>(std::move(paged), views, KeyboardResolve);
    g_keyboard_menu->expand(6);
    g_keyboard_extra_page = 0;
    guest_words[g_keyboard_dialog.form + 184] = 10;
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 10));
    CHECK(g_keyboard_extra_page == 1 && guest_words[g_keyboard_dialog.form + 184] == 1);
    guest_words[g_keyboard_dialog.form + 184] = 9;
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 9));
    CHECK(g_keyboard_extra_page == 0 && guest_words[g_keyboard_dialog.form + 184] == 9);
    g_keyboard_page.rows.insert(g_keyboard_page.rows.begin(), {KeyboardRow::Kind::Heading, 0});
    CHECK(KeyboardPageOpen(42));
    CHECK(guest_words[g_keyboard_page.form + 184] == 2);
    // Discard a view reset without losing an unrelated pending parent edit.
    g_keyboard_menu.reset();
    cvars[kKeyboardViewSettings[0]] = "99";
    g_settings_saved.store(false);
    CHECK(KeyboardPageOpen(42));
    CHECK(!g_keyboard_saved_parent);
    can_save = false;
    CHECK(KeyboardPageAccept(g_keyboard_page.form, int(reset + 1)));
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    if (g_keyboard_menu->screen() == km::Screen::ResetWarning)
        CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 1));
    CHECK(g_keyboard_menu->screen() == km::Screen::SaveError);
    CHECK(cvars[kKeyboardViewSettings[0]] != "99");
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 3));
    CHECK(cvars[kKeyboardViewSettings[0]] == "99");
    CHECK(!g_settings_saved.load());
    can_save = true;
    const int before_dirty_parent = saves;
    SaveMenuSettingsIfDirty();
    CHECK(saves == before_dirty_parent + 1);
    CHECK(saved_cvars[kKeyboardViewSettings[0]] == "99");
    g_keyboard_menu.reset();
    g_settings_saved.store(false);
    can_save = false;
    SaveMenuSettingsIfDirty();
    CHECK(!g_settings_saved.load());
    can_save = true;
    dirty_during_save = true;
    SaveMenuSettingsIfDirty();
    CHECK(!g_settings_saved.load());
    dirty_during_save = false;
    SaveMenuSettingsIfDirty();
    CHECK(g_settings_saved.load());
    // A direct save while the keyboard page is clean must update the parent
    // state that a later discard restores, on success and on failure.
    g_keyboard_menu = std::make_unique<km::Controller>(kb::defaults(), views, KeyboardResolve);
    g_keyboard_saved_parent = false;
    g_keyboard_saved_values[0] = "old snapshot";
    g_keyboard_saved_views[0] = "old view";
    g_settings_saved.store(false);
    PauseMenuSavePendingSettings();
    CHECK(g_settings_saved.load() && g_keyboard_saved_parent);
    CHECK(g_keyboard_saved_values == g_keyboard_menu->values());
    CHECK(g_keyboard_saved_views == g_keyboard_menu->views());
    g_settings_saved.store(false);
    can_save = false;
    PauseMenuSavePendingSettings();
    CHECK(!g_settings_saved.load() && !g_keyboard_saved_parent);
    can_save = true;
    g_keyboard_menu = std::make_unique<km::Controller>(kb::defaults(), views, KeyboardResolve);
    dirty_during_save = true;
    CHECK(KeyboardSave());
    CHECK(!g_settings_saved.load());
    dirty_during_save = false;
    // A window close arriving while the guest thread is applying a binding
    // must return without touching that in-progress keyboard transaction.
    auto close_values = kb::defaults();
    close_values[0] = "W,";
    g_keyboard_menu = std::make_unique<km::Controller>(std::move(close_values), views, KeyboardResolve);
    g_keyboard_menu->begin_capture(0, 1);
    km::capture_gate().begin();
    CHECK(km::capture_gate().event('J', true, false));
    larecomp::ui::opened[g_keyboard_page.form] = true;
    close_during_keyboard_set = true;
    KeyboardPageTick();
    CHECK(!close_during_keyboard_set);
    CHECK(close_thread_sets.load() == 0);
    CHECK(km::capture_gate().event('J', false, false));
    // A foreign save must wait for an in-progress callback instead of returning
    // while its already-pending edit and a separate change are still unsaved.
    for (bool overlay : {false, true}) {
        auto pending = kb::defaults();
        pending[0] = "W,";
        g_keyboard_menu = std::make_unique<km::Controller>(std::move(pending), views, KeyboardResolve);
        g_keyboard_menu->begin_capture(0, 1);
        km::capture_gate().begin();
        CHECK(km::capture_gate().event('J', true, false));
        cvars["unrelated"] = overlay ? "overlay" : "close";
        saved_cvars["unrelated"] = "old";
        g_settings_saved.store(false);
        keyboard_set_entered.store(false);
        release_keyboard_set.store(false);
        pause_keyboard_set.store(true);
        std::thread guest([] { KeyboardPageTick(); });
        while (!keyboard_set_entered.load()) std::this_thread::yield();
        std::atomic<bool> save_started{false}, save_finished{false};
        const auto start = std::chrono::steady_clock::now();
        std::thread foreign([&] {
            save_started.store(true);
            if (overlay) PauseMenuSaveOverlay({}); else PauseMenuSavePendingSettings();
            save_finished.store(true);
        });
        while (!save_started.load()) std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const bool returned_early = save_finished.load();
        release_keyboard_set.store(true);
        guest.join();
        foreign.join();
        CHECK(!returned_early);
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
        CHECK(saved_cvars["kb_drive_gas"] == "W,J");
        CHECK(saved_cvars["unrelated"] == (overlay ? "overlay" : "close"));
        CHECK(km::capture_gate().event('J', false, false));
    }
    // If a callback cannot finish before the deadline, preserve keyboard
    // lines and still write unrelated settings. The dirty state stays pending.
    for (bool overlay : {false, true}) {
        cvars["unrelated"] = overlay ? "overlay timeout" : "close timeout";
        saved_cvars["unrelated"] = "old";
        saved_cvars["kb_drive_gas"] = "original";
        held_value = "pending restart-only setting";
        saved_held = "old";
        g_settings_saved.store(false);
        std::unique_lock held(g_keyboard_state_mutex);
        const auto start = std::chrono::steady_clock::now();
        bool overlay_result = true;
        std::thread foreign([&] {
            if (overlay) overlay_result = PauseMenuSaveOverlay({});
            else PauseMenuSavePendingSettings();
        });
        foreign.join();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        held.unlock();
        CHECK(elapsed >= std::chrono::milliseconds(400));
        CHECK(elapsed < std::chrono::seconds(2));
        CHECK(!overlay || !overlay_result);
        CHECK(saved_cvars["unrelated"] == (overlay ? "overlay timeout" : "close timeout"));
        CHECK(saved_held == held_value);
        CHECK(saved_cvars["kb_drive_gas"] == "original");
        CHECK(!g_settings_saved.load());
    }
    CHECK(save_timeout_warnings.load() == 1);
    // The close thread must not scan the restart list while the guest grows it.
    auto racing = kb::defaults();
    racing[0] = "W,";
    g_keyboard_menu = std::make_unique<km::Controller>(std::move(racing), views, KeyboardResolve);
    g_keyboard_menu->begin_capture(0, 1);
    CHECK(g_keyboard_menu->input("J", false) == kb::Status::Applied);
    g_keyboard_pending_settings.fill(false);
    g_keyboard_pending_settings[0] = true;
    g_settings_saved.store(false);
    std::atomic<bool> watch_entered{false}, release_watch{false}, close_done{false};
    std::thread watch_guest([&] {
        test_restart_watches.With([&](auto& watches) {
            for (int i = 0; i < 1000; ++i)
                watches.push_back({"growth" + std::to_string(i), "0", "0"});
            watch_entered.store(true);
            while (!release_watch.load()) std::this_thread::yield();
        });
    });
    while (!watch_entered.load()) std::this_thread::yield();
    std::thread watch_close([&] { PauseMenuSavePendingSettings(); close_done.store(true); });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool watch_returned_early = close_done.load();
    release_watch.store(true);
    watch_guest.join();
    watch_close.join();
    CHECK(!watch_returned_early);
    CHECK(saved_cvars["kb_drive_gas"] == "W,J");
    // An overlay save retries a complete pending keyboard edit when possible.
    auto retry = kb::defaults();
    retry[0] = "W,";
    g_keyboard_menu = std::make_unique<km::Controller>(std::move(retry), views, KeyboardResolve);
    g_keyboard_menu->begin_capture(0, 1);
    CHECK(g_keyboard_menu->input("J", false) == kb::Status::Applied);
    g_keyboard_pending_settings.fill(false);
    g_keyboard_pending_settings[0] = true;
    cvars["kb_drive_gas"] = "W,";
    g_settings_saved.store(false);
    const auto default_before = default_saves;
    const auto overlay_before = overlay_saves;
    const std::filesystem::path overlay_path = "overlay-settings.toml";
    CHECK(PauseMenuSaveOverlay(overlay_path));
    CHECK(default_saves == default_before);
    CHECK(overlay_saves == overlay_before + 1);
    CHECK(last_overlay_path == overlay_path);
    CHECK(saved_cvars["kb_drive_gas"] == "W,J");
    CHECK(!g_keyboard_menu->dirty());
    // Measure the whole single-threaded host callback, including its fake save.
    auto longest = std::chrono::steady_clock::duration::zero();
    for (int i = 0; i < 100; ++i) {
        auto values = kb::defaults();
        values[0] = "W,";
        g_keyboard_menu = std::make_unique<km::Controller>(std::move(values), views, KeyboardResolve);
        g_keyboard_menu->begin_capture(0, 1);
        km::capture_gate().begin();
        CHECK(km::capture_gate().event('J', true, false));
        const auto start = std::chrono::steady_clock::now();
        KeyboardPageTick();
        longest = std::max(longest, std::chrono::steady_clock::now() - start);
        CHECK(km::capture_gate().event('J', false, false));
    }
    // Each guest entry must wait while a foreign save owns the state lock.
    using Entry = void (*)();
    const std::array<std::pair<const char*, Entry>, 8> entries{{
        {"dialog accept", +[] { (void)KeyboardDialogAccept(0, -1); }},
        {"dialog key", +[] { (void)KeyboardDialogKey(0, 0); }},
        {"dialog cancel", +[] { (void)KeyboardDialogCancel(0); }},
        {"page accept", +[] { (void)KeyboardPageAccept(0, -1); }},
        {"page cancel", +[] { (void)KeyboardPageCancel(0); }},
        {"page closed", +[] { KeyboardPageClosed(0); }},
        {"page open", +[] { (void)KeyboardPageOpen(0); }},
        {"page tick", +[] { KeyboardPageTick(); }},
    }};
    for (const auto& [name, entry] : entries) {
        std::unique_lock held(g_keyboard_state_mutex);
        std::atomic<bool> started{false}, done{false};
        std::thread guest([&] { started.store(true); entry(); done.store(true); });
        while (!started.load()) std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const bool entered_without_lock = done.load();
        held.unlock();
        guest.join();
        if (entered_without_lock) std::fprintf(stderr, "unlocked callback: %s\n", name);
        CHECK(!entered_without_lock);
    }
    std::printf("100 host binding callbacks, longest: %.3f ms (fake storage)\n",
                std::chrono::duration<double, std::milli>(longest).count());
    CHECK(larecomp::keyboard::radio_step_backs > 0);  // opening the page asks again
    // Horn takes P and keeps the radio row on it: the row's line is asked for although its value is its default.
    g_keyboard_menu.reset();
    for (const auto& action : kb::actions()) cvars[std::string(action.setting)] = action.defaults;
    larecomp::ui::opened[g_keyboard_page.form] = false;
    kept_cvars.clear();
    CHECK(KeyboardPageOpen(42));
    size_t horn = 0;
    for (size_t i = 0; i < kb::actions().size(); ++i)
        if (kb::actions()[i].id == "drive.horn") horn = i;
    g_keyboard_menu->begin_capture(horn, 1);
    KeyboardCaptured("P", false);
    CHECK(g_keyboard_menu->screen() == km::Screen::Conflict && kept_cvars.empty());
    CHECK(KeyboardDialogAccept(g_keyboard_dialog.form, 2));
    CHECK(cvars["kb_drive_horn"] == "G,P" && cvars["kb_drive_music_pause"] == "P");
    CHECK(kept_cvars == std::set<std::string>{"kb_drive_music_pause"});
    std::printf("keyboard native forms: %d checks passed\n", checks);
}
