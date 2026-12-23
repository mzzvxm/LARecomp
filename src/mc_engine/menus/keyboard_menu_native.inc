// Included by pause_menu.cpp inside its anonymous namespace. The forms and
// rows use the same native list classes as the other settings pages.
namespace km = larecomp::keyboard_menu;
namespace kb = larecomp::bindings;

struct KeyboardRow {
    enum class Kind { Heading, Action, Legacy, Reset, ResetExtra, Dialog } kind;
    KeyboardRow(Kind k, size_t index = 0) : kind(k), action(index) {}
    size_t action = 0;
    std::string key;
    std::string last;
    std::array<std::string, 2> column_key;
    std::array<std::string, 2> column_last;
    uint32_t guest_name = 0;
    uint32_t guest_row = 0;
};
struct KeyboardForm {
    uint32_t form = 0;
    uint32_t guest_description = 0;
    std::string description_key;
    std::string description;
    std::vector<KeyboardRow> rows;
};
KeyboardForm& g_keyboard_page = *new KeyboardForm;
KeyboardForm& g_keyboard_dialog = *new KeyboardForm;
std::unique_ptr<km::Controller>& g_keyboard_menu = *new std::unique_ptr<km::Controller>;
// Guest form callbacks can nest. Foreign saves wait only briefly for them.
std::recursive_timed_mutex& g_keyboard_state_mutex = *new std::recursive_timed_mutex;
bool g_keyboard_legacy = false;
bool g_keyboard_inspect = false;
bool g_keyboard_choose_extra_special = false;
bool g_keyboard_unavailable_key = false;
size_t g_keyboard_extra_page = 0;
size_t g_keyboard_legacy_page = 0;
size_t g_keyboard_inspect_page = 0;
size_t g_keyboard_conflict_page = 0;
int g_keyboard_pending_mouse = 0;
int g_keyboard_mouse_delay = 0;
std::array<bool, kb::actions().size()> g_keyboard_pending_settings{};
std::array<bool, 5> g_keyboard_pending_views{};
kb::Values g_keyboard_saved_values;
std::array<std::string, 5> g_keyboard_saved_views{};
bool g_keyboard_saved_parent = true;

constexpr auto& kKeyboardViewSettings = km::kViewSettings;

int KeyboardMapperResolve(std::string_view name) {
    const auto* mouse = larecomp::kbm::FindMouseKeyByName(name);
    const int key = mouse ? mouse->id : static_cast<int>(rex::ParseVirtualKey(name));
    return larecomp::keyboard::KeyHasGameScancode(key) ? key : 0;
}

int KeyboardResolve(std::string_view name) {
    const int key = KeyboardMapperResolve(name);
    return key && (larecomp::kbm::FindMouseKeyByName(name) ||
                   !larecomp::keyboard::KeyIsUiShortcut(key)) ? key : 0;
}

std::string KeyboardKeyName(int id) {
    static const auto* names = new std::vector<kb::KeyName>(kb::key_names());
    for (const auto& name : *names) if (name.id == id) return name.canonical;
    return {};
}

void KeyboardSetText(KeyboardRow& row, const std::string& text) {
    if (!row.guest_row || row.last == text) return;
    row.last = text;
    EnsureStringTableText(row.key.c_str(), text.c_str());
    CallGuestFn2(kSetRowLabelFn, row.guest_row, row.guest_name);
}

void KeyboardSetColumn(KeyboardRow& row, size_t column, const std::string& text) {
    if (column >= row.column_key.size() || row.column_key[column].empty() || row.column_last[column] == text) return;
    row.column_last[column] = text;
    EnsureStringTableText(row.column_key[column].c_str(), text.c_str());
}

bool KeyboardBuildForm(KeyboardForm& view, const char* title_key, const char* title,
                       const char* desc, const larecomp::ui::FormHandler& handler) {
    if (view.form) return true;
    uint8_t* base = GetMembase();
    if (!base || view.rows.empty()) return false;
    EnsureStringTableText(title_key, title);
    const std::string desc_key = std::string(title_key) + "_desc";
    EnsureStringTableText(desc_key.c_str(), desc);
    view.description_key = desc_key;
    view.description = desc;
    view.guest_description = AllocGuestString(desc_key.c_str());
    if (!view.guest_description) return false;
    for (size_t i = 0; i < view.rows.size(); ++i) {
        auto& row = view.rows[i];
        row.key = std::string(title_key) + "_" + std::to_string(i);
        EnsureStringTableText(row.key.c_str(), " ");
        row.guest_name = AllocGuestString(row.key.c_str());
        row.guest_row = CallGuestFn1(kGuestMallocFn, kRowObjectSize);
        if (!row.guest_name || !row.guest_row) return false;
        std::memset(base + row.guest_row, 0, kRowObjectSize);
        CallGuestFn3(kLabelRowCtorFn, row.guest_row, row.guest_name, 0);
    }
    const bool table = &view == &g_keyboard_page;
    const uint32_t form = larecomp::ui::CreateListForm(title_key, desc_key.c_str(), int(view.rows.size()), handler,
                                                       table ? 3 : 1);
    if (!form) return false;
    for (const auto& row : view.rows) if (!larecomp::ui::AddFormRow(form, row.guest_row)) return false;
    if (table) {
        const uint32_t keys = CallGuestFn1(kGuestMallocFn, uint32_t(view.rows.size() * 3 * 4));
        const uint32_t source = CallGuestFn1(kGuestMallocFn, 16);
        if (!keys || !source) return false;
        for (size_t i = 0; i < view.rows.size(); ++i) {
            auto& row = view.rows[i];
            WriteGuestBE32(keys + uint32_t(i * 12), row.guest_name);
            for (size_t column = 0; column < 2; ++column) {
                row.column_key[column] = row.key + "_cell" + std::to_string(column + 1);
                EnsureStringTableText(row.column_key[column].c_str(), " ");
                const uint32_t name = AllocGuestString(row.column_key[column].c_str());
                if (!name) return false;
                WriteGuestBE32(keys + uint32_t(i * 12 + (column + 1) * 4), name);
            }
        }
        WriteGuestBE32(source, kStrListVtable);
        WriteGuestBE32(source + 4, keys);
        WriteGuestBE32(source + 8, uint32_t(view.rows.size()));
        WriteGuestBE32(source + 12, 3);
        constexpr char header[] = "RxKeyboardEmptyHeader";
        EnsureStringTableText(header, " ");
        if (!larecomp::ui::SetFormTable(form, source, header, 3)) return false;
    }
    view.form = form;
    return true;
}

void KeyboardSelectFirst(uint32_t form, uint32_t row = 0) {
    const uint32_t list = larecomp::ui::FormList(form);
    if (!list) return;
    WriteGuestBE32(list + 184, row);
    WriteGuestBE32(list + 256, 0);
}

void KeyboardRefreshPage() {
    if (!g_keyboard_menu) return;
    for (auto& row : g_keyboard_page.rows) {
        std::string text;
        std::string first = " ", second = " ";
        switch (row.kind) {
        case KeyboardRow::Kind::Heading:
            switch (kb::actions()[row.action].group) {
            case kb::Group::Driving: text = "DRIVING"; break;
            case kb::Group::Menus: text = "MENUS"; break;
            case kb::Group::Extra: text = "EXTRA CONTROLLER BUTTONS"; break;
            }
            break;
        case KeyboardRow::Kind::Action: {
            auto cells = g_keyboard_menu->row_cells(row.action);
            text = std::move(cells.action);
            first = std::move(cells.first);
            second = std::move(cells.second);
            break;
        }
        case KeyboardRow::Kind::Legacy: text = "Legacy camera keys kept"; break;
        case KeyboardRow::Kind::Reset: text = "Reset to defaults"; break;
        case KeyboardRow::Kind::ResetExtra: text = "Reset extra buttons"; break;
        default: break;
        }
        KeyboardSetText(row, text);
        KeyboardSetColumn(row, 0, first);
        KeyboardSetColumn(row, 1, second);
    }
    larecomp::ui::RefreshFormList(g_keyboard_page.form);
}

std::vector<std::string> KeyboardLegacyLines() {
    std::vector<std::string> lines{"Legacy camera keys kept:", "Keys:"};
    auto add = [&](const std::string& value) {
        if (value.empty()) { lines.push_back("(empty)"); return; }
        for (size_t i = 0; i < value.size();) {
            const size_t n = km::utf8_prefix(std::string_view(value).substr(i), 36);
            if (!n) break;
            lines.push_back(value.substr(i, n));
            i += n;
        }
    };
    add(CvarGet("kb_drive_camera_keys"));
    lines.push_back("Views:");
    add(CvarGet("kb_drive_camera_views"));
    return lines;
}

std::vector<std::string> KeyboardInspectionLines() {
    const size_t action = g_keyboard_menu->action();
    std::vector<std::string> lines{std::string(kb::actions()[action].name)};
    const size_t count = std::max<size_t>(2, kb::slot_count(g_keyboard_menu->values()[action]));
    for (size_t slot = 0; slot < count; ++slot) {
        lines.push_back("Key " + std::to_string(slot + 1) + ":");
        const std::string value = g_keyboard_menu->slot_text(action, slot);
        for (size_t i = 0; i < value.size();) {
            const size_t n = km::utf8_prefix(std::string_view(value).substr(i), 36);
            if (!n) break;
            lines.push_back(value.substr(i, n));
            i += n;
        }
    }
    return lines;
}

void KeyboardRefreshDialog(bool first = false) {
    if (!g_keyboard_menu || !g_keyboard_dialog.form) return;
    std::array<std::string, 13> labels{};
    labels.fill(" ");
    const auto screen = g_keyboard_menu->screen();
    const size_t action = g_keyboard_menu->action();
    std::string description = "Choose an option.";
    int row_count = 13;
    if (g_keyboard_legacy || g_keyboard_inspect) {
        labels[0] = "Back";
        const auto lines = g_keyboard_legacy ? KeyboardLegacyLines() : KeyboardInspectionLines();
        const size_t page = g_keyboard_legacy ? g_keyboard_legacy_page : g_keyboard_inspect_page;
        for (size_t i = 0; i < 8 && page * 8 + i < lines.size(); ++i)
            labels[i + 1] = lines[page * 8 + i];
        if (page) labels[9] = "Previous";
        if ((page + 1) * 8 < lines.size()) labels[10] = "Next";
    } else switch (screen) {
    case km::Screen::Slots:
        labels[0] = "Cancel";
        labels[1] = "Slot 1: " + g_keyboard_menu->slot_compact(action, 0, 29);
        labels[2] = "Slot 2: " + g_keyboard_menu->slot_compact(action, 1, 29);
        labels[3] = g_keyboard_menu->more(action) ? "+" + std::to_string(g_keyboard_menu->more(action)) + " more" : "Add another key";
        labels[4] = "Choose Esc or Backspace - slot 1";
        labels[5] = "Choose Esc or Backspace - slot 2";
        labels[6] = std::string(kb::actions()[action].name);
        if (kb::actions()[action].group == kb::Group::Extra) {
            labels[7] = "These keys send extra pad buttons.";
            labels[10] = "Assign the pad button in Customize.";
        }
        labels[8] = "(?) means unsupported.";
        labels[9] = "View full key names";
        break;
    case km::Screen::ExtraSlots: {
        labels[0] = g_keyboard_choose_extra_special ? "Cancel" : "Back";
        const size_t count = g_keyboard_menu->extra_count();
        for (size_t i = 0; i < 8; ++i) {
            const size_t extra = g_keyboard_extra_page * 8 + i;
            if (extra < count) labels[i + 1] = "Key " + std::to_string(extra + 3) + ": " + g_keyboard_menu->slot_compact(action, extra + 2, 25);
            else if (extra == count) labels[i + 1] = "Add key";
        }
        if (g_keyboard_extra_page) labels[9] = "Previous";
        if ((g_keyboard_extra_page + 1) * 8 <= count) labels[10] = "Next";
        if (!g_keyboard_choose_extra_special) {
            labels[11] = "View full key names";
            labels[12] = "Choose Esc or Backspace";
        } else labels[12] = "Select a key slot";
        break;
    }
    case km::Screen::Capture:
        labels[0] = "Cancel";
        labels[1] = "Choose Esc or Backspace";
        labels[2] = "Press a key or mouse button";
        labels[3] = "Esc: Cancel";
        labels[4] = "Backspace: Clear";
        if (g_keyboard_unavailable_key) labels[5] = "This key is not available.";
        break;
    case km::Screen::ChooseSpecial:
        labels[0] = "Cancel"; labels[1] = "Escape"; labels[2] = "Backspace";
        labels[3] = "Choose Esc or Backspace";
        break;
    case km::Screen::Conflict:
        labels[0] = "Cancel"; labels[1] = "Replace";
        if (!g_keyboard_menu->intercepted()) labels[2] = "Keep both";
        row_count = g_keyboard_menu->intercepted() ? 2 : 3;
        if (!g_keyboard_menu->conflicts().empty()) {
            const auto& conflicts = g_keyboard_menu->conflicts();
            const auto& other = kb::actions()[conflicts[g_keyboard_conflict_page]];
            if (g_keyboard_menu->intercepted()) {
                description = "This key is used by " + std::string(g_keyboard_menu->interceptor_name()) +
                              "\rand won't act as a keyboard key.";
            } else {
                description = g_keyboard_menu->pending_key() + " is already used for\r" +
                              std::string(other.name) + ".\rWhat would you like to do?";
            }
            if (conflicts.size() > 1) description += "\rLeft / Right: " +
                std::to_string(g_keyboard_conflict_page + 1) + "/" + std::to_string(conflicts.size());
        }
        break;
    case km::Screen::Required:
        labels[0] = "OK"; labels[1] = "Keep at least one key for this action."; break;
    case km::Screen::ResetKeyboard:
        labels[0] = "Cancel"; labels[1] = "Reset";
        labels[2] = "Reset keyboard and mouse bindings";
        labels[3] = "to defaults?"; break;
    case km::Screen::ResetExtra:
        labels[0] = "Cancel"; labels[1] = "Reset";
        labels[2] = "Reset extra controller buttons";
        labels[3] = "to defaults?"; break;
    case km::Screen::ResetWarning:
        labels[0] = "Cancel"; labels[1] = "Reset anyway";
        {
            const auto warning = g_keyboard_menu->reset_warning();
            labels[2] = warning.first + " is used by " + warning.second + ".";
            labels[3] = "That default key will not work until";
            labels[4] = "the extra button is changed.";
        }
        break;
    case km::Screen::SaveError:
        labels[0] = "Try again"; labels[1] = "Could not save controls. Try again.";
        labels[2] = "Back"; labels[3] = "Leave without saving"; break;
    default: break;
    }
    for (size_t i = 0; i < labels.size(); ++i) KeyboardSetText(g_keyboard_dialog.rows[i], labels[i]);
    larecomp::ui::SetFormRowCount(g_keyboard_dialog.form, row_count);
    if (g_keyboard_dialog.description != description) {
        g_keyboard_dialog.description = description;
        EnsureStringTableText(g_keyboard_dialog.description_key.c_str(), description.c_str());
        CallGuestFn2(kSetRowLabelFn, g_keyboard_dialog.form + 496, g_keyboard_dialog.guest_description);
        larecomp::ui::RefreshFormDescription(g_keyboard_dialog.form);
    }
    if (first) KeyboardSelectFirst(g_keyboard_dialog.form);
    larecomp::ui::RefreshFormList(g_keyboard_dialog.form);
}

bool KeyboardSave(const std::filesystem::path* path = nullptr) {
    // A radio row's line has to be written when the player edited it or chose to share its default key, even though its value
    // is the default: with no line the next start would take it for a row nobody has set and empty it.
    for (size_t i : kb::radio_rows_to_keep(g_keyboard_menu->values(),
             std::vector<bool>(g_keyboard_pending_settings.begin(), g_keyboard_pending_settings.end()), KeyboardResolve))
        larecomp::NoteKeptCvar(kb::actions()[i].setting);
    bool accepted = true;
    for (size_t i = 0; i < g_keyboard_pending_settings.size(); ++i) {
        if (!g_keyboard_pending_settings[i]) continue;
        if (CvarSet(kb::actions()[i].setting.data(), g_keyboard_menu->values()[i].c_str()))
            g_keyboard_pending_settings[i] = false;
        else accepted = false;
    }
    for (size_t i = 0; i < g_keyboard_pending_views.size(); ++i) {
        if (!g_keyboard_pending_views[i]) continue;
        if (CvarSet(kKeyboardViewSettings[i], g_keyboard_menu->views()[i].c_str()))
            g_keyboard_pending_views[i] = false;
        else accepted = false;
    }
    if (!accepted) {
        g_settings_saved.store(false, std::memory_order_relaxed);
        g_keyboard_menu->saved(false);
        return false;
    }
    g_settings_saved.store(true, std::memory_order_relaxed);
    const bool saved = path ? SaveSettingsAtPath(*path) : SaveSettingsNow();
    if (!saved) g_settings_saved.store(false, std::memory_order_relaxed);
    g_keyboard_menu->saved(saved);
    if (saved) {
        g_keyboard_saved_values = g_keyboard_menu->values();
        g_keyboard_saved_views = g_keyboard_menu->views();
        g_keyboard_saved_parent = g_settings_saved.load(std::memory_order_relaxed);
    }
    return saved;
}

bool KeyboardDiscard() {
    bool restored = true;
    for (size_t i = 0; i < g_keyboard_saved_values.size(); ++i) {
        const char* name = kb::actions()[i].setting.data();
        if (CvarGet(name) != g_keyboard_saved_values[i] && !CvarSet(name, g_keyboard_saved_values[i].c_str()))
            restored = false;
    }
    for (size_t i = 0; i < g_keyboard_saved_views.size(); ++i) {
        const char* name = kKeyboardViewSettings[i];
        if (CvarGet(name) != g_keyboard_saved_views[i] && !CvarSet(name, g_keyboard_saved_views[i].c_str()))
            restored = false;
    }
    if (!restored) {
        // A partial rollback must not make a later retry save a mixture of
        // restored and edited values.
        for (size_t i = 0; i < g_keyboard_saved_values.size(); ++i)
            if (CvarGet(kb::actions()[i].setting.data()) != g_keyboard_menu->values()[i]) {
                g_keyboard_pending_settings[i] = true;
                CvarSet(kb::actions()[i].setting.data(), g_keyboard_menu->values()[i].c_str());
            }
        for (size_t i = 0; i < g_keyboard_saved_views.size(); ++i)
            if (CvarGet(kKeyboardViewSettings[i]) != g_keyboard_menu->views()[i]) {
                g_keyboard_pending_views[i] = true;
                CvarSet(kKeyboardViewSettings[i], g_keyboard_menu->views()[i].c_str());
            }
        return false;
    }
    g_keyboard_pending_settings.fill(false);
    g_keyboard_pending_views.fill(false);
    g_settings_saved.store(g_keyboard_saved_parent, std::memory_order_relaxed);
    g_keyboard_menu->saved(true);
    return true;
}

void SaveMenuSettingsIfDirty() {
    std::lock_guard lock(g_keyboard_state_mutex);
    if (g_keyboard_menu && g_keyboard_menu->dirty()) {
        // Retry pending writes before saving and refresh the discard snapshot.
        if (!g_settings_saved.load(std::memory_order_relaxed) && !KeyboardSave())
            SaveSettingsNow(true);
    } else if (!g_settings_saved.exchange(true, std::memory_order_relaxed)) {
        const bool saved = SaveSettingsNow();
        if (!saved) g_settings_saved.store(false, std::memory_order_relaxed);
        if (g_keyboard_menu) {
            g_keyboard_saved_parent = g_settings_saved.load(std::memory_order_relaxed);
            if (saved) {
                g_keyboard_saved_values = g_keyboard_menu->values();
                g_keyboard_saved_views = g_keyboard_menu->views();
            }
        }
    }
}

void KeyboardWrite(const kb::Values& before, const std::array<std::string, 5>& before_views) {
    bool changed = false;
    for (size_t i = 0; i < before.size(); ++i) {
        if (before[i] == g_keyboard_menu->values()[i]) continue;
        g_keyboard_pending_settings[i] = true;
        changed = true;
    }
    for (size_t i = 0; i < before_views.size(); ++i) {
        if (before_views[i] == g_keyboard_menu->views()[i]) continue;
        g_keyboard_pending_views[i] = true;
        changed = true;
    }
    if (changed) { g_settings_saved.store(false, std::memory_order_relaxed); KeyboardSave(); }
    KeyboardRefreshPage();
}

void KeyboardCloseDialogIfPage() {
    if (g_keyboard_menu && g_keyboard_menu->screen() == km::Screen::Page && !g_keyboard_legacy && !g_keyboard_inspect)
        larecomp::ui::CloseForm(g_keyboard_dialog.form);
    else KeyboardRefreshDialog(true);
}

void KeyboardStartCapture(size_t action, size_t slot) {
    g_keyboard_menu->begin_capture(action, slot);
    g_keyboard_unavailable_key = false;
    g_keyboard_pending_mouse = 0;
    km::capture_gate().begin();
    larecomp::keyboard::ReleaseKeysForCapture();
    KeyboardRefreshDialog(true);
}

void KeyboardFinishCapture() {
    g_keyboard_pending_mouse = 0;
    g_keyboard_mouse_delay = 0;
    g_keyboard_unavailable_key = false;
    km::capture_gate().finish();
}

void KeyboardCaptured(std::string_view name, bool explicit_choice) {
    const auto before = g_keyboard_menu->values();
    const auto before_views = g_keyboard_menu->views();
    const auto status = g_keyboard_menu->input(name, explicit_choice);
    if (status == kb::Status::Conflict) g_keyboard_conflict_page = 0;
    g_keyboard_unavailable_key = status == kb::Status::Invalid;
    if (status != kb::Status::Invalid) KeyboardFinishCapture();
    if (status == kb::Status::Applied) KeyboardWrite(before, before_views);
    KeyboardCloseDialogIfPage();
}

bool KeyboardDialogAccept(uint32_t, int row) {
    std::lock_guard lock(g_keyboard_state_mutex);
    if (!g_keyboard_menu || row < 0) return false;
    if (g_keyboard_legacy || g_keyboard_inspect) {
        const bool legacy = g_keyboard_legacy;
        auto& page = legacy ? g_keyboard_legacy_page : g_keyboard_inspect_page;
        const size_t count = legacy ? KeyboardLegacyLines().size() : KeyboardInspectionLines().size();
        if (row == 0) {
            g_keyboard_legacy = false;
            g_keyboard_inspect = false;
            if (legacy) larecomp::ui::CloseForm(g_keyboard_dialog.form);
        }
        else if (row == 9 && page) { --page; KeyboardRefreshDialog(); return true; }
        else if (row == 10 && (page + 1) * 8 < count) {
            ++page;
            if ((page + 1) * 8 >= count) KeyboardSelectFirst(g_keyboard_dialog.form, 1);
            KeyboardRefreshDialog(); return true;
        }
        else return false;
        KeyboardRefreshDialog(true);
        return true;
    }
    const auto screen = g_keyboard_menu->screen();
    const size_t action = g_keyboard_menu->action();
    if (screen == km::Screen::Slots) {
        if (row == 0) g_keyboard_menu->dismiss();
        else if (row == 1 || row == 2) { KeyboardStartCapture(action, size_t(row - 1)); return true; }
        else if (row == 3) {
            const size_t position = g_keyboard_menu->add_position(action);
            if (!g_keyboard_menu->more(action) && position < 2) { KeyboardStartCapture(action, position); return true; }
            g_keyboard_extra_page = 0; g_keyboard_menu->expand(action);
        }
        else if (row == 4 || row == 5) { g_keyboard_menu->begin_capture(action, size_t(row - 4)); g_keyboard_menu->choose_special(false); }
        else if (row == 9) { g_keyboard_inspect = true; g_keyboard_inspect_page = 0; }
        else return false;
    } else if (screen == km::Screen::ExtraSlots) {
        if (row == 0) {
            if (g_keyboard_choose_extra_special) g_keyboard_choose_extra_special = false;
            else g_keyboard_menu->open_slots(action);
        }
        else if (row >= 1 && row <= 8 && g_keyboard_extra_page * 8 + size_t(row - 1) <= g_keyboard_menu->extra_count()) {
            const size_t position = 2 + g_keyboard_extra_page * 8 + size_t(row - 1);
            if (g_keyboard_choose_extra_special) {
                g_keyboard_choose_extra_special = false;
                g_keyboard_menu->begin_capture(action, position);
                g_keyboard_menu->choose_special(false);
            } else { KeyboardStartCapture(action, position); return true; }
        } else if (row == 9 && g_keyboard_extra_page) { --g_keyboard_extra_page; KeyboardRefreshDialog(); return true; }
        else if (row == 10 && (g_keyboard_extra_page + 1) * 8 <= g_keyboard_menu->extra_count()) {
            ++g_keyboard_extra_page;
            if ((g_keyboard_extra_page + 1) * 8 > g_keyboard_menu->extra_count())
                KeyboardSelectFirst(g_keyboard_dialog.form, 1);
            KeyboardRefreshDialog(); return true;
        }
        else if (row == 11 && !g_keyboard_choose_extra_special) { g_keyboard_inspect = true; g_keyboard_inspect_page = 0; }
        else if (row == 12 && !g_keyboard_choose_extra_special) g_keyboard_choose_extra_special = true;
        else return false;
    } else if (screen == km::Screen::Capture) {
        if (row == 0) { KeyboardFinishCapture(); g_keyboard_menu->dismiss(); }
        else if (row == 1) { KeyboardFinishCapture(); g_keyboard_menu->choose_special(); }
        else return false;
    } else if (screen == km::Screen::ChooseSpecial) {
        if (row == 0) {
            g_keyboard_menu->dismiss();
            if (g_keyboard_menu->screen() == km::Screen::Capture) {
                km::capture_gate().begin(); larecomp::keyboard::ReleaseKeysForCapture();
            }
        }
        else if (row == 1 || row == 2) { KeyboardCaptured(row == 1 ? "Escape" : "Backspace", true); return true; }
        else return false;
    } else if (screen == km::Screen::Conflict) {
        if (row < 0 || row > 2 || (row == 2 && g_keyboard_menu->intercepted())) return false;
        const auto before = g_keyboard_menu->values();
        const auto views = g_keyboard_menu->views();
        const auto choice = row == 0 ? kb::Choice::Cancel : row == 1 ? kb::Choice::Replace : kb::Choice::KeepBoth;
        if (g_keyboard_menu->resolve_conflict(choice) == kb::Status::Applied) KeyboardWrite(before, views);
    } else if (screen == km::Screen::ResetKeyboard || screen == km::Screen::ResetExtra || screen == km::Screen::ResetWarning) {
        if (row > 1) return false;
        const auto before = g_keyboard_menu->values();
        const auto views = g_keyboard_menu->views();
        if (g_keyboard_menu->confirm_reset(row == 1) == kb::Status::Applied) KeyboardWrite(before, views);
    } else if (screen == km::Screen::Required) {
        if (row != 0) return false;
        g_keyboard_menu->dismiss();
    } else if (screen == km::Screen::SaveError) {
        if (row == 0) { if (KeyboardSave()) g_keyboard_menu->dismiss(); }
        else if (row == 2) g_keyboard_menu->dismiss();
        else if (row == 3) {
            if (!KeyboardDiscard()) return true;
            g_keyboard_menu->dismiss();
            while (g_keyboard_menu->screen() != km::Screen::Page) g_keyboard_menu->dismiss();
            larecomp::ui::CloseForm(g_keyboard_dialog.form);
            larecomp::ui::CloseForm(g_keyboard_page.form);
            return true;
        }
        else return false;
    } else return false;
    KeyboardCloseDialogIfPage();
    return true;
}

bool KeyboardDialogKey(uint32_t, uint32_t key) {
    std::lock_guard lock(g_keyboard_state_mutex);
    if (!g_keyboard_menu || g_keyboard_menu->screen() != km::Screen::Conflict) return false;
    key &= 0xFF;
    if ((key == '3' || key == '5') && g_keyboard_conflict_page) --g_keyboard_conflict_page;
    else if ((key == '4' || key == '6') && g_keyboard_conflict_page + 1 < g_keyboard_menu->conflicts().size())
        ++g_keyboard_conflict_page;
    else return false;
    KeyboardRefreshDialog();
    return true;
}

bool KeyboardDialogCancel(uint32_t) {
    std::lock_guard lock(g_keyboard_state_mutex);
    if (!g_keyboard_menu) return false;
    if (g_keyboard_legacy) { g_keyboard_legacy = false; larecomp::ui::CloseForm(g_keyboard_dialog.form); return true; }
    if (g_keyboard_inspect) { g_keyboard_inspect = false; KeyboardRefreshDialog(true); return true; }
    if (g_keyboard_menu->screen() == km::Screen::ExtraSlots && g_keyboard_choose_extra_special) {
        g_keyboard_choose_extra_special = false;
        KeyboardRefreshDialog(true);
        return true;
    }
    if (g_keyboard_menu->screen() == km::Screen::SaveError) {
        g_keyboard_menu->dismiss();
        KeyboardCloseDialogIfPage();
        return true;
    }
    KeyboardFinishCapture();
    if (g_keyboard_menu->screen() == km::Screen::ExtraSlots) g_keyboard_menu->open_slots(g_keyboard_menu->action());
    else g_keyboard_menu->dismiss();
    if (g_keyboard_menu->screen() == km::Screen::Capture) {
        km::capture_gate().begin();
        larecomp::keyboard::ReleaseKeysForCapture();
    }
    KeyboardCloseDialogIfPage();
    return true;
}

bool KeyboardPageAccept(uint32_t form, int row) {
    std::lock_guard lock(g_keyboard_state_mutex);
    if (!g_keyboard_menu || row < 0 || size_t(row) >= g_keyboard_page.rows.size()) return false;
    const auto& item = g_keyboard_page.rows[size_t(row)];
    if (item.kind == KeyboardRow::Kind::Heading) return false;
    if (item.kind == KeyboardRow::Kind::Action) g_keyboard_menu->open_slots(item.action);
    else if (item.kind == KeyboardRow::Kind::Legacy) { g_keyboard_legacy = true; g_keyboard_legacy_page = 0; }
    else if (item.kind == KeyboardRow::Kind::Reset) g_keyboard_menu->ask_reset_keyboard();
    else if (item.kind == KeyboardRow::Kind::ResetExtra) g_keyboard_menu->ask_reset_extra();
    else return false;
    KeyboardRefreshDialog(true);
    larecomp::ui::OpenForm(g_keyboard_dialog.form, form);
    return true;
}

bool KeyboardPageCancel(uint32_t form) {
    std::lock_guard lock(g_keyboard_state_mutex);
    if (!g_keyboard_menu || !g_keyboard_menu->dirty() || KeyboardSave()) return false;
    KeyboardRefreshDialog(true);
    larecomp::ui::OpenForm(g_keyboard_dialog.form, form);
    return true;
}

void KeyboardPageClosed(uint32_t) {
    std::lock_guard lock(g_keyboard_state_mutex);
    KeyboardFinishCapture();
    if (g_keyboard_menu && !g_keyboard_menu->dirty()) g_keyboard_menu.reset();
    else if (g_keyboard_menu) {
        while (g_keyboard_menu->screen() != km::Screen::Page) g_keyboard_menu->dismiss();
        if (larecomp::ui::FormIsOpen(g_keyboard_dialog.form)) larecomp::ui::CloseForm(g_keyboard_dialog.form);
    }
}

bool KeyboardPageOpen(uint32_t from) {
    std::lock_guard lock(g_keyboard_state_mutex);
    if (g_keyboard_page.rows.empty()) {
        kb::Group previous = kb::Group::Extra;
        for (size_t i = 0; i < kb::actions().size(); ++i) {
            const auto group = kb::actions()[i].group;
            if (i && group == kb::Group::Menus && previous == kb::Group::Driving)
                g_keyboard_page.rows.push_back({KeyboardRow::Kind::Legacy});
            if (i == 0 || group != previous) g_keyboard_page.rows.push_back({KeyboardRow::Kind::Heading, i});
            g_keyboard_page.rows.push_back({KeyboardRow::Kind::Action, i});
            previous = group;
        }
        g_keyboard_page.rows.push_back({KeyboardRow::Kind::Reset});
        g_keyboard_page.rows.push_back({KeyboardRow::Kind::ResetExtra});
        for (int i = 0; i < 13; ++i) g_keyboard_dialog.rows.push_back({KeyboardRow::Kind::Dialog});
    }
    larecomp::ui::FormHandler page_handler;
    page_handler.accept = KeyboardPageAccept;
    page_handler.cancel = KeyboardPageCancel;
    page_handler.closed = KeyboardPageClosed;
    larecomp::ui::FormHandler dialog_handler;
    dialog_handler.accept = KeyboardDialogAccept;
    dialog_handler.cancel = KeyboardDialogCancel;
    dialog_handler.key = KeyboardDialogKey;
    if (!KeyboardBuildForm(g_keyboard_page, "RxKeyboardMenu", "KEYBOARD AND MOUSE", "Select an action to change its keys.", page_handler) ||
        !KeyboardBuildForm(g_keyboard_dialog, "RxKeyboardDialog", "KEYBOARD AND MOUSE", "Choose an option.", dialog_handler)) return false;
    if (!g_keyboard_menu || !g_keyboard_menu->dirty()) {
        larecomp::keyboard::StepBackRadioKeys();  // a key freed since the start gives its radio row the default again
        kb::Values values;
        for (const auto& action : kb::actions()) values.push_back(CvarGet(action.setting.data()));
        std::array<std::string, 5> views;
        for (size_t i = 0; i < views.size(); ++i) views[i] = CvarGet(kKeyboardViewSettings[i]);
        g_keyboard_saved_values = values;
        g_keyboard_saved_views = views;
        g_keyboard_saved_parent = g_settings_saved.load(std::memory_order_relaxed);
        g_keyboard_menu = std::make_unique<km::Controller>(std::move(values), std::move(views), KeyboardResolve,
                                                           KeyboardMapperResolve);
        g_keyboard_pending_settings.fill(false);
        g_keyboard_pending_views.fill(false);
    }
    g_keyboard_legacy = false;
    g_keyboard_inspect = false;
    g_keyboard_choose_extra_special = false;
    KeyboardRefreshPage();
    larecomp::ui::OpenForm(g_keyboard_page.form, from);
    for (size_t i = 0; i < g_keyboard_page.rows.size(); ++i) {
        if (g_keyboard_page.rows[i].kind == KeyboardRow::Kind::Action) {
            KeyboardSelectFirst(g_keyboard_page.form, uint32_t(i));
            break;
        }
    }
    larecomp::ui::RefreshFormList(g_keyboard_page.form);
    return true;
}

void KeyboardPageTick() {
    std::lock_guard lock(g_keyboard_state_mutex);
    if (!g_keyboard_menu) return;
    if (!larecomp::ui::FormIsOpen(g_keyboard_page.form)) { KeyboardPageClosed(0); return; }
    if (g_keyboard_menu->screen() != km::Screen::Capture) return;
    int id = km::capture_gate().take();
    if (id == -1) { KeyboardFinishCapture(); g_keyboard_menu->dismiss(); KeyboardCloseDialogIfPage(); return; }
    if (id == 1) { g_keyboard_pending_mouse = id; g_keyboard_mouse_delay = 12; }
    else if (id) {
        const auto name = KeyboardKeyName(id);
        if (!name.empty()) KeyboardCaptured(name, false);
        else { g_keyboard_unavailable_key = true; KeyboardRefreshDialog(); }
    }
    if (g_keyboard_pending_mouse && --g_keyboard_mouse_delay <= 0) {
        g_keyboard_pending_mouse = 0;
        if (g_keyboard_menu->screen() == km::Screen::Capture) KeyboardCaptured("LMB", false);
    }
}
