#pragma once

// Our additions to the garage's menu files, as text, so that a mod's copy of
// a menu can be amended too: every place is looked for first, and nothing is
// touched when one is missing. No game dependency (menu_xml_rules_test.cpp).

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mc::menu_xml {

// The text with what is inside comments blanked, at the same positions.
inline std::string Visible(std::string text) {
    for (size_t at = text.find("<!--"); at != std::string::npos; at = text.find("<!--", at)) {
        const size_t close = text.find("-->", at + 4);
        const size_t end = close == std::string::npos ? text.size() : close + 3;
        std::fill(text.begin() + at, text.begin() + end, ' ');
        at = end;
    }
    return text;
}

// One past the '>' of the tag starting at `at`; a '>' in a quoted value does
// not end it.
inline size_t TagEnd(std::string_view text, size_t at) {
    char quote = 0;
    for (; at < text.size(); ++at) {
        const char c = text[at];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            return at + 1;
        }
    }
    return std::string_view::npos;
}

inline bool StateTag(std::string_view text, size_t at) {
    if (at == std::string_view::npos || text.compare(at, 6, "<state") != 0 || at + 6 >= text.size())
        return false;
    const unsigned char next = static_cast<unsigned char>(text[at + 6]);
    return std::isspace(next) || next == '>' || next == '/';
}

// One past the '>' of the tag starting at `at` (for closing tags), spaces
// before the '>' allowed.
inline size_t CloseTagEnd(std::string_view text, size_t at, std::string_view name) {
    if (at == std::string_view::npos || at + 2 + name.size() > text.size()) return std::string_view::npos;
    if (text.compare(at, 2, "</") != 0 || text.compare(at + 2, name.size(), name) != 0)
        return std::string_view::npos;
    for (size_t p = at + 2 + name.size(); p < text.size(); ++p) {
        if (text[p] == '>') return p + 1;
        if (!std::isspace(static_cast<unsigned char>(text[p]))) break;
    }
    return std::string_view::npos;
}

inline bool SelfClosingTag(std::string_view text, size_t open, size_t end) {
    if (end <= open + 1) return false;
    size_t p = end - 1;  // the '>'
    if (text[p] == '>' && p > open) --p;
    while (p > open && std::isspace(static_cast<unsigned char>(text[p]))) --p;
    return p > open && text[p] == '/';
}

// An attribute of a start tag, with or without spaces around '=' and in
// either quote. `tag` runs from '<' to the end of the start tag.
inline bool TagAttribute(std::string_view tag, std::string_view name, std::string& value) {
    if (tag.empty() || tag[0] != '<') return false;
    size_t at = 1;
    while (at < tag.size() && !std::isspace(static_cast<unsigned char>(tag[at])) &&
           tag[at] != '>' && tag[at] != '/')
        ++at;
    while (at < tag.size()) {
        while (at < tag.size() && std::isspace(static_cast<unsigned char>(tag[at]))) ++at;
        if (at >= tag.size() || tag[at] == '>' || tag[at] == '/') break;
        const size_t name_start = at;
        while (at < tag.size() && !std::isspace(static_cast<unsigned char>(tag[at])) &&
               tag[at] != '=' && tag[at] != '>' && tag[at] != '/')
            ++at;
        const std::string_view attr = tag.substr(name_start, at - name_start);
        while (at < tag.size() && std::isspace(static_cast<unsigned char>(tag[at]))) ++at;
        if (at < tag.size() && tag[at] == '=') {
            ++at;
            while (at < tag.size() && std::isspace(static_cast<unsigned char>(tag[at]))) ++at;
            if (at >= tag.size()) return false;
            std::string_view val;
            if (tag[at] == '"' || tag[at] == '\'') {
                const char quote = tag[at++];
                const size_t start = at;
                while (at < tag.size() && tag[at] != quote) ++at;
                if (at >= tag.size()) return false;
                val = tag.substr(start, at - start);
                ++at;
            } else {
                const size_t start = at;
                while (at < tag.size() && !std::isspace(static_cast<unsigned char>(tag[at])) &&
                       tag[at] != '>')
                    ++at;
                val = tag.substr(start, at - start);
            }
            if (attr == name) {
                value = std::string(val);
                return true;
            }
        }
    }
    return false;
}

inline bool TagHasAttribute(std::string_view text, size_t open, size_t end, std::string_view name,
                            std::string_view value) {
    if (end == std::string_view::npos || end <= open) return false;
    std::string got;
    return TagAttribute(text.substr(open, end - open), name, got) && got == value;
}

// A <state> element: where its start tag begins, where its closing tag begins
// (equal to `end` when self-closing), and one past its end.
struct Span {
    size_t open = 0, close = 0, end = 0;
    bool self_closing = false;
};

// The element whose start tag begins at `open`, from text Visible() gave.
inline std::optional<Span> StateAt(std::string_view visible, size_t open) {
    if (!StateTag(visible, open)) return std::nullopt;
    const size_t tag_end = TagEnd(visible, open);
    if (tag_end == std::string_view::npos) return std::nullopt;
    if (SelfClosingTag(visible, open, tag_end)) return Span{open, tag_end, tag_end, true};
    size_t depth = 1;
    size_t at = tag_end;
    while (at < visible.size()) {
        const size_t lt = visible.find('<', at);
        if (lt == std::string_view::npos) return std::nullopt;
        if (StateTag(visible, lt)) {
            const size_t end = TagEnd(visible, lt);
            if (end == std::string_view::npos) return std::nullopt;
            if (!SelfClosingTag(visible, lt, end)) ++depth;
            at = end;
        } else if (const size_t end = CloseTagEnd(visible, lt, "state"); end != std::string_view::npos) {
            if (--depth == 0) return Span{open, lt, end, false};
            at = end;
        } else {
            at = lt + 1;
        }
    }
    return std::nullopt;
}

inline std::optional<Span> State(std::string_view visible, std::string_view id) {
    for (size_t at = visible.find("<state"); at != std::string_view::npos;
         at = visible.find("<state", at + 1)) {
        if (!StateTag(visible, at)) continue;
        const size_t end = TagEnd(visible, at);
        if (end == std::string_view::npos) break;
        if (TagHasAttribute(visible, at, end, "id", id)) return StateAt(visible, at);
    }
    return std::nullopt;
}

inline bool HasState(std::string_view visible, std::string_view id) {
    for (size_t at = visible.find("<state"); at != std::string_view::npos;
         at = visible.find("<state", at + 1)) {
        if (!StateTag(visible, at)) continue;
        const size_t end = TagEnd(visible, at);
        if (end == std::string_view::npos) break;
        if (TagHasAttribute(visible, at, end, "id", id)) return true;
    }
    return false;
}

// An insertion at a byte position of the original text. Applied last first,
// so earlier positions still hold.
struct Insert {
    size_t at = 0;
    std::string text;
};

inline void ApplyInserts(std::string& text, std::vector<Insert>& inserts) {
    std::stable_sort(inserts.begin(), inserts.end(),
                     [](const Insert& a, const Insert& b) { return a.at > b.at; });
    for (const Insert& insert : inserts) text.insert(insert.at, insert.text);
}

struct VinylWords {
    std::string export_key;    // the export row's text key
    uint32_t export_preset;    // the preset index that stands for "write a file"
    std::string notice_state;  // the message box that says where the file went
    std::string title_key, text_key;
    uint32_t extra_rows;       // package rows to add
};

struct VinylResult {
    bool rows = false;        // the package rows were added
    bool export_row = false;  // EXPORT TO FILE was added
    bool notice_box = false;  // the message box was added
    bool exporting = false;   // the export row or its message box was added
    uint32_t list_rows = 0;   // row numbers in use in the package list afterwards
    std::string missing;      // what was not found, for the log
};

// A list numbered past this is not one to add to.
inline constexpr uint32_t kMaxRowNumber = 4095;

// The highest SetVinylPresetIndex number inside `text`, and whether any
// number was found or one was absurdly high.
inline bool HighestPresetIndex(std::string_view text, uint32_t& highest, bool& any, bool& too_high) {
    constexpr std::string_view kCall = "SetVinylPresetIndex(";
    any = false;
    too_high = false;
    highest = 0;
    for (size_t at = text.find(kCall); at != std::string_view::npos; at = text.find(kCall, at + 1)) {
        size_t p = at + kCall.size();
        while (p < text.size() && std::isspace(static_cast<unsigned char>(text[p]))) ++p;
        if (p < text.size() && text[p] == '+') ++p;
        uint32_t value = 0;
        bool digit_seen = false, over = false;
        while (p < text.size() && std::isdigit(static_cast<unsigned char>(text[p]))) {
            const uint32_t digit = uint32_t(text[p] - '0');
            if (value > (kMaxRowNumber + 1 - digit) / 10)
                over = true;
            else
                value = value * 10 + digit;
            digit_seen = true;
            ++p;
        }
        if (!digit_seen) continue;
        any = true;
        if (over || value > kMaxRowNumber) {
            too_high = true;
        } else {
            highest = std::max(highest, value);
        }
    }
    return any;
}

// Adds `words.extra_rows` Dynamic rows to "Vinyl_Preset_Selection", numbered
// on from its highest existing index (so a mod's longer list keeps its own
// numbers); adds EXPORT TO FILE after "UserPreset3" and its message box
// before "VinylPasteError". Each part is added only when its place is there
// and it is not already there. A missing part does not stop the others.
inline VinylResult AmendVinyls(std::string& text, const VinylWords& words) {
    VinylResult result;
    const std::string visible = Visible(text);
    const auto miss = [&result](const std::string& what) {
        result.missing += (result.missing.empty() ? "" : ", ") + what;
    };
    std::vector<Insert> inserts;

    // Package rows: after the last Dynamic child of the list.
    size_t rows_at = std::string::npos;
    uint32_t highest = 0;
    if (const auto list = State(visible, "Vinyl_Preset_Selection");
        list && !list->self_closing) {
        bool numbered = false, too_high = false;
        for (size_t at = TagEnd(visible, list->open); at < list->close;) {
            const size_t lt = visible.find('<', at);
            if (lt == std::string_view::npos || lt >= list->close) break;
            if (StateTag(visible, lt)) {
                const size_t tag_end = TagEnd(visible, lt);
                if (tag_end == std::string_view::npos || tag_end > list->end) break;
                if (TagHasAttribute(visible, lt, tag_end, "type", "Dynamic")) {
                    const auto row = StateAt(visible, lt);
                    if (!row || row->end > list->end) {
                        break;
                    }
                    const std::string_view inside = std::string_view(visible).substr(
                        row->open, row->end - row->open);
                    bool row_any = false, row_too_high = false;
                    uint32_t row_highest = 0;
                    HighestPresetIndex(inside, row_highest, row_any, row_too_high);
                    if (row_any) numbered = true;
                    too_high |= row_too_high;
                    highest = std::max(highest, row_highest);
                    rows_at = row->end;
                    at = row->end;
                    continue;
                }
                const auto child = StateAt(visible, lt);
                at = child ? child->end : tag_end;
            } else {
                at = lt + 1;
            }
        }
        if (rows_at == std::string::npos || !numbered || too_high) rows_at = std::string::npos;
    }
    if (rows_at != std::string::npos && words.extra_rows > 0 &&
        highest + words.extra_rows + 1 > highest) {
        std::string rows;
        for (uint32_t i = highest + 1; i <= highest + words.extra_rows; ++i)
            rows += "\r\n    <state type=\"Dynamic\">\r\n      <onenter expr=\"garage.SetVinylPresetIndex(" +
                    std::to_string(i) +
                    ")\"></onenter>\r\n      <data name=\"userdefined\" expr=\"-1\"></data>\r\n    </state>";
        inserts.push_back({rows_at, std::move(rows)});
        result.rows = true;
        result.list_rows = highest + 1 + words.extra_rows;
    } else if (words.extra_rows > 0) {
        miss("the package rows (no numbered Dynamic row in Vinyl_Preset_Selection)");
    }

    // EXPORT TO FILE, after the third preset slot, and its message box.
    if (!HasState(visible, "UserPresetFile")) {
        if (const auto preset = State(visible, "UserPreset3")) {
            inserts.push_back(
                {preset->end,
                 "\r\n    <state id=\"UserPresetFile\" desc=\"" + words.export_key +
                     "\">\r\n      <onenter expr=\"garage.SetVinylPresetIndex(" +
                     std::to_string(words.export_preset) +
                     ")\"></onenter>\r\n      <transition event=\"uinput.action_pressed\">"
                     "\r\n        <action expr=\"game.playSound('UI_MENU_SELECT')\"></action>"
                     "\r\n        <action expr=\"garage.SavePresetVinyl()\"></action>"
                     "\r\n      </transition>\r\n    </state>"});
            result.export_row = true;
        } else {
            miss("EXPORT TO FILE (no UserPreset3)");
        }
    }
    if (!HasState(visible, words.notice_state)) {
        if (const auto box = State(visible, "VinylPasteError")) {
            const std::string& notice = words.notice_state;
            inserts.push_back(
                {box->open,
                 "<state id=\"" + notice + "\" class=\"UIMessageBox\">"
                     "\r\n    <transition event=\"uinput.cancel_pressed\"></transition>"
                     "\r\n    <data name=\"title\" expr=\"" + words.title_key + "\"></data>"
                     "\r\n    <data name=\"description\" expr=\"" + words.text_key + "\"></data>"
                     "\r\n    <state id=\"" + notice + "_Ok\" desc=\"Common_Ok\" class=\"UIComponent\">"
                     "\r\n      <transition event=\"uinput.action_pressed\">"
                     "\r\n        <action expr=\"game.playSound('UI_MENU_SELECT')\"></action>"
                     "\r\n        <action expr=\"UI.DeactivateAndUnfocus(" + notice + ")\"></action>"
                     "\r\n      </transition>\r\n    </state>\r\n  </state>\r\n\r\n  "});
            result.notice_box = true;
        } else {
            miss("EXPORT TO FILE (no VinylPasteError box)");
        }
    }
    result.exporting = result.export_row || result.notice_box;
    ApplyInserts(text, inserts);
    return result;
}

// One row the paint shop gains: the name of its closed state marks it as
// already there; its XML is passed in as built by taillight_color.cpp.
struct PaintRowXml {
    std::string label;
    std::string closed_state;
    std::string states;
    std::string rows;
    std::string onenter;
};

struct PaintResult {
    bool changed = false;
    bool already = false;
    std::string missing;
};

// One past the closing tag of the <onenter> element that contains `match`.
inline size_t OnenterEnd(std::string_view visible, size_t match, size_t lower, size_t upper) {
    const size_t open = visible.rfind("<onenter", match);
    if (open == std::string_view::npos || open < lower || open >= match) return std::string_view::npos;
    const size_t tag_end = TagEnd(visible, open);
    if (tag_end == std::string_view::npos || tag_end > upper) return std::string_view::npos;
    if (SelfClosingTag(visible, open, tag_end)) return tag_end;
    const size_t close = CloseTagEnd(visible, tag_end, "onenter");
    return close != std::string_view::npos && close <= upper ? close : std::string_view::npos;
}

// Adds the taillight and headlight color rows to the paint menu: the row
// states last inside "PartColorMenu", their onenter after the PickColorB
// color matching, and their picker states after "ColorPicker". Nothing is
// touched when the places are missing; rows already present are not added
// again.
inline PaintResult AddPaintRows(std::string& text, const std::vector<PaintRowXml>& rows) {
    PaintResult result;
    const std::string visible = Visible(text);
    std::vector<const PaintRowXml*> need;
    for (const PaintRowXml& row : rows)
        if (!HasState(visible, row.closed_state)) need.push_back(&row);
    if (need.empty()) {
        result.already = true;
        result.missing = "TAILLIGHTS and HEADLIGHTS (already there)";
        return result;
    }

    const auto parts = State(visible, "PartColorMenu");
    const auto picker = State(visible, "ColorPicker");
    if (!parts || parts->self_closing || !picker || picker->self_closing || picker->open < parts->end) {
        result.missing = "TAILLIGHTS and HEADLIGHTS (no PartColorMenu or ColorPicker)";
        return result;
    }
    constexpr std::string_view kMatch = "garage.MatchStateColorsToSavegame(PickColorB,6)";
    const size_t match = visible.find(kMatch, parts->open);
    if (match == std::string_view::npos || match >= parts->close) {
        result.missing = "TAILLIGHTS and HEADLIGHTS (no PickColorB color matching in PartColorMenu)";
        return result;
    }
    const size_t onenter_at = OnenterEnd(visible, match, parts->open, parts->close);
    if (onenter_at == std::string_view::npos || onenter_at <= match) {
        result.missing = "TAILLIGHTS and HEADLIGHTS (no PickColorB onenter)";
        return result;
    }

    std::string states, rows_xml, onenter;
    for (const PaintRowXml* row : need) {
        states += row->states;
        rows_xml += row->rows;
        onenter += row->onenter;
    }
    std::vector<Insert> inserts;
    inserts.push_back({onenter_at, std::move(onenter)});
    inserts.push_back({parts->close, std::move(rows_xml)});
    inserts.push_back({picker->end, std::move(states)});
    ApplyInserts(text, inserts);
    result.changed = true;
    return result;
}

// Whether the paint menu has PartColorMenu right before ColorPicker, which is
// where the CARBON FIBER row and submenu go: `close` is set to PartColorMenu's
// closing tag, `picker` to ColorPicker's start tag.
inline bool PartColorPlaces(const std::string& text, size_t& close, size_t& picker) {
    const std::string visible = Visible(text);
    const auto parts = State(visible, "PartColorMenu");
    const auto color = State(visible, "ColorPicker");
    if (!parts || parts->self_closing || !color || parts->end > color->open) return false;
    if (visible.find_first_not_of(" \t\r\n", parts->end) != color->open) return false;
    close = parts->close;
    picker = color->open;
    return true;
}

struct CarbonResult {
    bool row_added = false;
    bool menu_added = false;
    bool changed() const { return row_added || menu_added; }
    bool already = false;
    std::string missing;
};

// Adds the CARBON FIBER row last inside PartColorMenu and its submenu right
// after it, before ColorPicker. Each piece is skipped when already present.
inline CarbonResult AddCarbonMenu(std::string& text, const std::string& open_id,
                                  const std::string& menu_id, const std::string& open_row,
                                  const std::string& menu_state) {
    CarbonResult result;
    const std::string visible = Visible(text);
    const bool has_row = HasState(visible, open_id);
    const bool has_menu = HasState(visible, menu_id);
    if (has_row && has_menu) {
        result.already = true;
        result.missing = "CARBON FIBER (already there)";
        return result;
    }
    size_t close = 0, picker = 0;
    if (!PartColorPlaces(text, close, picker)) {
        result.missing = "CARBON FIBER (no PartColorMenu beside ColorPicker)";
        return result;
    }
    std::vector<Insert> inserts;
    if (!has_row) {
        inserts.push_back({close, open_row});
        result.row_added = true;
    }
    if (!has_menu) {
        inserts.push_back({picker, menu_state});
        result.menu_added = true;
    }
    ApplyInserts(text, inserts);
    return result;
}

struct PhotoResult {
    bool added = false;
    bool already = false;
    std::string missing;
};

// Adds the photo export message box before the root's closing tag.
inline PhotoResult AddPhotoBox(std::string& text, std::string_view notice_state,
                               std::string_view title_key, std::string_view text_key) {
    PhotoResult result;
    const std::string visible = Visible(text);
    if (HasState(visible, notice_state)) {
        result.already = true;
        result.missing = "EXPORT PHOTO's message box (already there)";
        return result;
    }
    size_t open = visible.find("<scxml");
    while (open != std::string_view::npos) {
        const size_t after = open + 6;
        if (after < visible.size() &&
            (std::isspace(static_cast<unsigned char>(visible[after])) || visible[after] == '>' ||
             visible[after] == '/'))
            break;
        open = visible.find("<scxml", after);
    }
    if (open == std::string_view::npos || TagEnd(visible, open) == std::string_view::npos) {
        result.missing = "EXPORT PHOTO's message box (no scxml root)";
        return result;
    }
    const size_t close = visible.rfind("</scxml");
    if (close == std::string_view::npos || CloseTagEnd(visible, close, "scxml") == std::string_view::npos ||
        close < open) {
        result.missing = "EXPORT PHOTO's message box (no closing scxml tag)";
        return result;
    }
    const std::string box =
        std::string("   <state id=\"") + std::string(notice_state) + "\" class=\"UIMessageBox\">"
        "\r\n      <transition event=\"uinput.cancel_pressed\"></transition>"
        "\r\n      <data name=\"title\" expr=\"" + std::string(title_key) + "\"></data>"
        "\r\n      <data name=\"description\" expr=\"" + std::string(text_key) + "\"></data>"
        "\r\n      <state id=\"" + std::string(notice_state) + "_Ok\" desc=\"Common_Ok\" class=\"UIComponent\">"
        "\r\n         <transition event=\"uinput.action_pressed\">"
        "\r\n            <action expr=\"game.playSound('UI_MENU_SELECT')\"></action>"
        "\r\n            <action expr=\"UI.DeactivateAndUnfocus(" + std::string(notice_state) + ")\"></action>"
        "\r\n         </transition>\r\n      </state>\r\n   </state>\r\n\r\n";
    text.insert(close, box);
    result.added = true;
    return result;
}

struct GamerWords {
    std::string prompt_map = "OLPL_PromptMap";
    std::string list_state = "GPSPlayerList";
    std::string prompt_state = "RxVoteKick";
    std::string prompt_key = "RxVoteKickPrompt";
    int icon = 3;  // the game's number of the button: 1 A, 2 B, 3 X, 4 Y, 6 RB
};

struct GamerResult {
    bool prompt_added = false;
    bool transition_added = false;
    bool changed() const { return prompt_added || transition_added; }
    bool already = false;
    std::string missing;
};

inline bool HasGamerTransition(std::string_view visible, const Span& list, const std::string& prompt_map) {
    const std::string target = "nav.SetPrompt(" + prompt_map + ")";
    for (size_t at = visible.find("<transition", list.open); at != std::string_view::npos;
         at = visible.find("<transition", at + 1)) {
        if (at >= list.end) break;
        const size_t end = TagEnd(visible, at);
        if (end == std::string_view::npos) break;
        if (TagHasAttribute(visible, at, end, "event", "net.gamerListChange") &&
            TagHasAttribute(visible, at, end, "target", target))
            return true;
    }
    return false;
}

// Adds VOTE TO KICK as the last prompt state in OLPL_PromptMap and the gamer
// list change transition inside GPSPlayerList.
inline GamerResult AddGamerList(std::string& text, const GamerWords& words) {
    GamerResult result;
    const std::string visible = Visible(text);
    const bool has_prompt = HasState(visible, words.prompt_state);
    const auto prompts = State(visible, words.prompt_map);
    const auto list = State(visible, words.list_state);
    const bool has_transition =
        list && !list->self_closing && HasGamerTransition(visible, *list, words.prompt_map);
    const bool need_prompt = !has_prompt;
    const bool need_transition = !has_transition;
    if (!need_prompt && !need_transition) {
        result.already = true;
        result.missing = "VOTE TO KICK (already there)";
        return result;
    }
    const bool prompt_place = prompts && !prompts->self_closing;
    const bool list_place = list && !list->self_closing;
    if ((need_prompt && !prompt_place) || (need_transition && !list_place)) {
        result.missing = "VOTE TO KICK (no OLPL_PromptMap or GPSPlayerList)";
        return result;
    }
    std::vector<Insert> inserts;
    if (need_prompt) {
        inserts.push_back(
            {prompts->close,
             std::string("\r\n        <state id=\"") + words.prompt_state + "\" desc=\"" + words.prompt_key +
                 "\"><data name=\"fs_iconID\" expr=\"" + std::to_string(words.icon) + "\"></data></state>"});
        result.prompt_added = true;
    }
    if (need_transition) {
        inserts.push_back(
            {TagEnd(visible, list->open),
             "\r\n            <transition event=\"net.gamerListChange\" "
             "target=\"nav.SetPrompt(" + words.prompt_map + ")\"></transition>"});
        result.transition_added = true;
    }
    ApplyInserts(text, inserts);
    return result;
}

}  // namespace mc::menu_xml
