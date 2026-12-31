// The garage menu additions (menu_xml_rules.h), on made-up menus: no game, no SDK.
#include "menu_xml_rules.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++g_failed;
    }
}

size_t Count(const std::string& text, const std::string& what) {
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
    return n;
}

std::string IndexCall(int index) { return "SetVinylPresetIndex(" + std::to_string(index) + ")"; }

std::string DynamicRow(int index, const char* newline = "\n", const char* indent = "  ") {
    return std::string("<state type=\"Dynamic\">") + newline + indent + "<onenter expr=\"garage." +
           IndexCall(index) + "\"></onenter>" + newline + "</state>" + newline;
}

std::string Selection(const std::vector<int>& indices, const char* newline = "\n", const char* indent = "  ") {
    std::string out = std::string(indent) + "<state id=\"Vinyl_Preset_Selection\">" + newline;
    for (int index : indices) out += DynamicRow(index, newline, indent) + indent;
    return out + "</state>" + newline;
}

const mc::menu_xml::VinylWords kWords{"KEY_EXPORT", 3, "NoticeBox", "KEY_TITLE", "KEY_TEXT", 3};
const mc::menu_xml::VinylWords kGameWords{"KEY_EXPORT", 3, "NoticeBox", "KEY_TITLE", "KEY_TEXT", 100};

std::string SlotsAndBox(const char* newline = "\n") {
    return std::string("<scxml>") + newline +
           "  <state id=\"Slots\">" + newline +
           "    <state id=\"UserPreset3\">" + newline +
           "      <onenter expr=\"garage." + IndexCall(2) + "\"></onenter>" + newline +
           "    </state>" + newline +
           "  </state>" + newline +
           "  <state id=\"VinylPasteError\" class=\"UIMessageBox\">" + newline +
           "    <state id=\"VinylPasteError_Ok\"/>" + newline +
           "  </state>" + newline;
}

std::string GameShape(int rows = 50, const char* newline = "\n") {
    std::vector<int> indices;
    for (int i = 0; i < rows; ++i) indices.push_back(i);
    return SlotsAndBox(newline) + Selection(indices, newline) + "</scxml>" + newline;
}

void VinylGameShape() {
    using mc::menu_xml::AmendVinyls;
    std::string text = GameShape(50);
    const auto result = AmendVinyls(text, kGameWords);
    Check(result.rows && result.export_row && result.notice_box && result.exporting && result.missing.empty(),
          "game shape: both rows and the export part are added");
    Check(result.list_rows == 150, "game shape: the list ends at row 150");
    Check(Count(text, "type=\"Dynamic\"") == 150, "game shape: 100 package rows added");
    for (int i = 0; i < 150; ++i)
        Check(Count(text, IndexCall(i)) == ((i == 2 || i == 3) ? 2u : 1u),
              "game shape: every index once, 2 is the slot and 3 also exports");
    Check(text.find(IndexCall(50)) < text.find(IndexCall(100)) && text.find(IndexCall(149)) < text.find("</scxml>"),
          "game shape: new rows follow the last old row");
    Check(text.find("id=\"UserPreset3\"") < text.find("id=\"UserPresetFile\"") &&
              text.find("id=\"UserPresetFile\"") < text.find("id=\"VinylPasteError\""),
          "game shape: the export row follows the third slot");
    Check(text.find("id=\"NoticeBox\"") < text.find("id=\"VinylPasteError\""),
          "game shape: the notice box precedes the paste error box");
}

void VinylModMoreRows() {
    using mc::menu_xml::AmendVinyls;
    // A mod's list keeps its own numbers, including a sparse high one.
    std::vector<int> indices;
    for (int i = 0; i < 60; ++i) indices.push_back(i);
    indices.push_back(101);
    std::string text = SlotsAndBox() + Selection(indices) + "</scxml>\n";
    const auto result = AmendVinyls(text, kWords);
    Check(result.rows && result.export_row && result.notice_box, "mod rows: all parts added");
    Check(result.list_rows == 105, "mod rows: numbered on from the highest existing row");
    Check(Count(text, IndexCall(60)) == 0 && Count(text, IndexCall(102)) == 1 && Count(text, IndexCall(104)) == 1 &&
              Count(text, IndexCall(105)) == 0,
          "mod rows: no number is used twice");
    Check(text.find(IndexCall(101)) < text.find(IndexCall(102)) &&
              text.find(IndexCall(104)) < text.find("</scxml>"),
          "mod rows: new rows follow the mod's last row inside the list");

    // The same, with Unix line ends and uneven indentation.
    indices.clear();
    for (int i = 0; i < 5; ++i) indices.push_back(i);
    std::string unix_text = "<scxml>\n<state id=\"UserPreset3\">\n</state>\n"
                            "<state id=\"VinylPasteError\">\n</state>\n" +
                            Selection(indices, "\n", "\t\t") + "</scxml>\n";
    const auto unix_result = AmendVinyls(unix_text, kWords);
    Check(unix_result.rows && unix_result.export_row && unix_result.notice_box, "unix line ends: all parts added");
    Check(unix_result.list_rows == 8, "unix line ends: rows numbered on");
    Check(Count(unix_text, IndexCall(7)) == 1 && Count(unix_text, "type=\"Dynamic\"") == 8,
          "unix line ends: rows are inside the list");
}

void VinylMissingSavePart() {
    using mc::menu_xml::AmendVinyls;
    // No Save Preset at all: the package rows still arrive.
    std::string text = "<scxml>\n" + Selection({0, 1, 2}) + "</scxml>\n";
    auto result = AmendVinyls(text, kWords);
    Check(result.rows && !result.export_row && !result.notice_box && !result.exporting,
          "no save part: the package rows still arrive");
    Check(result.missing.find("UserPreset3") != std::string::npos, "no save part: the log names what is missing");
    Check(Count(text, "type=\"Dynamic\"") == 6, "no save part: rows added");
    Check(text.find("id=\"UserPresetFile\"") == std::string::npos, "no save part: no export row invented");

    // No package list: the export row and its box still arrive.
    text = "<scxml>\n<state id=\"UserPreset3\">\n</state>\n"
           "<state id=\"VinylPasteError\">\n</state>\n</scxml>\n";
    result = AmendVinyls(text, kWords);
    Check(!result.rows && result.export_row && result.notice_box && result.missing.find("package rows") != std::string::npos,
          "no list: export still arrives");
    Check(Count(text, "id=\"UserPresetFile\"") == 1 && Count(text, "id=\"NoticeBox\"") == 1,
          "no list: export row and box added");

    // Save slot there, paste box gone: the export row still arrives.
    text = "<scxml>\n<state id=\"UserPreset3\">\n</state>\n" + Selection({0}) + "</scxml>\n";
    result = AmendVinyls(text, kWords);
    Check(result.rows && result.export_row && !result.notice_box && result.missing.find("VinylPasteError") != std::string::npos,
          "no paste box: the row and its export arrive");
    Check(Count(text, "id=\"UserPresetFile\"") == 1, "no paste box: export row added once");
}

void VinylAlreadyHasOurs() {
    using mc::menu_xml::AmendVinyls;
    std::string text = "<scxml>\n<state id=\"UserPreset3\">\n</state>\n"
                       "<state id=\"UserPresetFile\">\n</state>\n"
                       "<state id=\"NoticeBox\">\n</state>\n"
                       "<state id=\"VinylPasteError\">\n</state>\n" +
                       Selection({0, 1}) + "</scxml>\n";
    const auto result = AmendVinyls(text, kWords);
    Check(result.rows && !result.export_row && !result.notice_box && !result.exporting,
          "already ours: the export row and box are not added twice");
    Check(Count(text, "id=\"UserPresetFile\"") == 1 && Count(text, "id=\"NoticeBox\"") == 1,
          "already ours: one of each stays");
    Check(Count(text, "type=\"Dynamic\"") == 5, "already ours: missing package rows still arrive");

    // A menu already complete for our named parts: a second pass adds no
    // duplicate row or box (the anonymous package rows are numbered on).
    text = GameShape(4);
    AmendVinyls(text, kWords);
    const std::string once = text;
    const auto again = AmendVinyls(text, kWords);
    Check(again.rows && !again.export_row && !again.notice_box && !again.exporting,
          "second pass: named parts are not added again");
    Check(Count(text, "id=\"UserPresetFile\"") == 1 && Count(text, "id=\"NoticeBox\"") == 1,
          "second pass: one export row and one box");
    Check(text != once && text.find(IndexCall(7)) != std::string::npos, "second pass: rows continue numbering");
}

void VinylGarbage() {
    using mc::menu_xml::AmendVinyls;
    const std::vector<std::string> cases = {
        "", "not xml at all", "<scxml>", "<state id=\"UserPreset3\">",
        std::string("<state id=\"Vinyl_Preset_Selection\">") + DynamicRow(0),
        std::string("<state id=\"Vinyl_Preset_Selection\"/>") + DynamicRow(0),
        "<state id=\"Vinyl_Preset_Selection\">" + DynamicRow(99999999) + "</state>",
        "<state id=\"Vinyl_Preset_Selection\">" + DynamicRow(-1) + "</state>"};
    for (const std::string& bad : cases) {
        std::string text = bad;
        const auto result = AmendVinyls(text, kWords);
        Check(!result.rows && !result.export_row && text == bad, "garbage: left alone");
        Check(!result.missing.empty(), "garbage: says why");
    }
    // A comment is not a place.
    std::string commented = "<scxml>\n<!-- <state id=\"UserPreset3\"></state> "
                            "<state id=\"Vinyl_Preset_Selection\">" + DynamicRow(0) +
                            "</state> -->\n</scxml>\n";
    const std::string before = commented;
    const auto result = AmendVinyls(commented, kWords);
    Check(!result.rows && !result.export_row && commented == before, "commented places are not places");
}

void PhotoBox() {
    using mc::menu_xml::AddPhotoBox;
    std::string text = "<scxml>\n  <state id=\"Other\">\n  </state>\n</scxml>\n";
    auto result = AddPhotoBox(text, "PhotoBox", "TITLE", "TEXT");
    Check(result.added && result.missing.empty(), "photo: box added");
    Check(text.find("id=\"PhotoBox\"") < text.find("</scxml>"), "photo: box is before the root close");
    Check(Count(text, "id=\"PhotoBox\"") == 1, "photo: one box");
    const std::string once = text;
    result = AddPhotoBox(text, "PhotoBox", "TITLE", "TEXT");
    Check(!result.added && result.already && text == once, "photo: not added twice");
    for (const std::string& bad : {"", "garbage", "<scxml>", "</scxml>", "<!-- </scxml> -->"}) {
        text = bad;
        result = AddPhotoBox(text, "PhotoBox", "TITLE", "TEXT");
        Check(!result.added && text == bad, "photo: garbage left alone");
    }
}

mc::menu_xml::PaintRowXml TailRow() {
    return {"TAILLIGHTS", "RxTail_Closed", "\n<state id=\"RxTail_Picker\"></state>\n",
            "\n<state id=\"RxTail_Closed\"></state>\n<state id=\"RxTail_Open\"></state>\n",
            "\n<onenter expr=\"garage.MatchMiscColor(22)\"></onenter>"};
}
mc::menu_xml::PaintRowXml HeadRow() {
    return {"HEADLIGHTS", "RxHead_Closed", "\n<state id=\"RxHead_Picker\"></state>\n",
            "\n<state id=\"RxHead_Closed\"></state>\n<state id=\"RxHead_Open\"></state>\n",
            "\n<onenter expr=\"garage.MatchMiscColor(25)\"></onenter>"};
}

std::string PaintShape(const char* newline = "\n", const char* indent = "  ") {
    return std::string("<scxml>") + newline +
           indent + "<state id=\"PartColorMenu\">" + newline +
           indent + indent + "<onenter expr=\"garage.MatchStateColorsToSavegame(PickColorB,6)\"></onenter>" + newline +
           indent + indent + "<state id=\"Color_B_Closed\">" + newline +
           indent + indent + indent + "<include src=\"elements/PaintColor.sc\" count=\"40\"></include>" + newline +
           indent + indent + "</state>" + newline +
           indent + "</state>" + newline +
           indent + "<state id=\"ColorPicker\">" + newline +
           indent + indent + "<data name=\"fs_template\" expr=\"117\"></data>" + newline +
           indent + "</state>" + newline +
           "</scxml>" + newline;
}

void PaintRows() {
    using mc::menu_xml::AddPaintRows;
    const std::vector<mc::menu_xml::PaintRowXml> rows{TailRow(), HeadRow()};
    std::string text = PaintShape();
    auto result = AddPaintRows(text, rows);
    Check(result.changed && !result.already && result.missing.empty(), "paint: rows added");
    Check(Count(text, "RxTail_Closed") == 1 && Count(text, "RxTail_Picker") == 1 &&
              Count(text, "RxHead_Open") == 1,
          "paint: both rows and pickers present");
    Check(text.find("RxTail_Closed") < text.find("id=\"ColorPicker\"") &&
              text.find("MatchMiscColor(22)") > text.find("MatchStateColorsToSavegame(PickColorB,6)") &&
              text.find("MatchMiscColor(22)") < text.find("MatchStateColorsToSavegame(PickColorB,6)") + 300,
          "paint: rows inside PartColorMenu and the onenter right after the match");
    Check(text.find("RxTail_Picker") > text.find("id=\"ColorPicker\"") &&
              text.find("RxTail_Picker") < text.find("</scxml>"),
          "paint: picker states follow ColorPicker");
    const std::string once = text;
    result = AddPaintRows(text, rows);
    Check(!result.changed && result.already && text == once, "paint: not added twice");

    // One row already there: only the other is added.
    text = PaintShape("\n", "\t");
    const size_t at = text.find("id=\"ColorPicker\"");
    text.insert(at - 7, "\n<state id=\"RxTail_Closed\"></state>\n");
    const std::string with_tail = text;
    result = AddPaintRows(text, rows);
    Check(result.changed && Count(text, "RxTail_Closed") == 1 && Count(text, "RxHead_Closed") == 1,
          "paint: only the missing row is added");
    Check(text.find("RxTail_Closed") < text.find("id=\"ColorPicker\"") &&
              text.find("RxHead_Picker") > text.find("id=\"ColorPicker\""),
          "paint: unix line ends and tabs still find the places");
    Check(text.size() > with_tail.size(), "paint: text grew");

    for (const std::string& bad : {"", "garbage", "<scxml></scxml>",
                                   "<state id=\"ColorPicker\"></state><state id=\"PartColorMenu\"></state>",
                                   "<state id=\"PartColorMenu\"><onenter expr=\"other\"></onenter></state>"
                                   "<state id=\"ColorPicker\"></state>"}) {
        text = bad;
        result = AddPaintRows(text, rows);
        Check(!result.changed && text == bad, "paint: missing places leave it alone");
    }
}

std::string CarbonShape(const char* newline = "\n") {
    return std::string("<scxml>") + newline +
           "  <state id=\"PartColorMenu\">" + newline +
           "    <state id=\"Color_B_Closed\"></state>" + newline +
           "  </state>" + newline +
           "  <!-- a comment -->" + newline +
           "  <state id=\"ColorPicker\">" + newline + "  </state>" + newline +
           "</scxml>" + newline;
}

void CarbonMenu() {
    using mc::menu_xml::AddCarbonMenu;
    std::string text = CarbonShape();
    auto result = AddCarbonMenu(text, "RxCarbonOpen", "RxCarbonMenu", "\n<state id=\"RxCarbonOpen\"></state>\n",
                                "\n<state id=\"RxCarbonMenu\"></state>\n");
    Check(result.changed() && result.row_added && result.menu_added, "carbon: row and submenu added");
    const auto visible = mc::menu_xml::Visible(text);
    const auto parts = mc::menu_xml::State(visible, "PartColorMenu");
    const auto picker = mc::menu_xml::State(visible, "ColorPicker");
    const size_t row_at = text.find("RxCarbonOpen");
    const size_t menu_at = text.find("RxCarbonMenu");
    Check(parts && picker && row_at > parts->open && row_at < parts->close &&
              menu_at > parts->end && menu_at < picker->open,
          "carbon: row last in PartColorMenu, submenu before ColorPicker");
    const std::string once = text;
    result = AddCarbonMenu(text, "RxCarbonOpen", "RxCarbonMenu", "ROW", "MENU");
    Check(!result.changed() && result.already && text == once, "carbon: not added twice");

    // One piece already there: only the other is added.
    text = CarbonShape("\r\n");
    text += "<!-- x -->";
    result = AddCarbonMenu(text, "RxCarbonOpen", "RxCarbonMenu", "ROW", "MENU");
    Check(result.row_added && result.menu_added, "carbon: crlf shape still works");
    std::string partial = CarbonShape() +
                          "<state id=\"RxCarbonOpen\"></state>";
    result = AddCarbonMenu(partial, "RxCarbonOpen", "RxCarbonMenu", "ROW", "MENU");
    Check(!result.row_added && result.menu_added && Count(partial, "RxCarbonOpen") == 1,
          "carbon: existing row not duplicated");

    for (const std::string& bad : {"", "garbage",
                                   "<state id=\"ColorPicker\"></state><state id=\"PartColorMenu\"></state>",
                                   "<state id=\"PartColorMenu\"/><state id=\"ColorPicker\"></state>",
                                   "<state id=\"PartColorMenu\"></state><state id=\"Between\"/>"
                                   "<state id=\"ColorPicker\"></state>"}) {
        text = bad;
        result = AddCarbonMenu(text, "RxCarbonOpen", "RxCarbonMenu", "ROW", "MENU");
        Check(!result.changed() && text == bad, "carbon: missing places leave it alone");
    }
}

std::string GamerShape(bool list_first = true, const char* newline = "\n") {
    const std::string list = std::string("  <state id=\"GPSPlayerList\">") + newline +
                             "    <state id=\"Row\"/>" + newline + "  </state>" + newline;
    const std::string prompts = std::string("  <state id=\"OLPL_PromptMap\">") + newline +
                                "    <state id=\"OLPLPrompt_Card\"/>" + newline + "  </state>" + newline;
    return std::string("<scxml>") + newline + (list_first ? list + prompts : prompts + list) + "</scxml>" + newline;
}

void GamerList() {
    using mc::menu_xml::AddGamerList;
    using mc::menu_xml::GamerWords;
    const GamerWords words;
    std::string text = GamerShape();
    auto result = AddGamerList(text, words);
    Check(result.changed() && result.prompt_added && result.transition_added, "gamer list: both added");
    Check(text.find("RxVoteKick") > text.find("id=\"OLPL_PromptMap\"") &&
              text.find("RxVoteKick") < text.find("</state>", text.find("id=\"OLPL_PromptMap\"")),
          "gamer list: prompt state last inside OLPL_PromptMap");
    Check(text.find("net.gamerListChange") > text.find("id=\"GPSPlayerList\"") &&
              text.find("net.gamerListChange") < text.find("</state>", text.find("id=\"GPSPlayerList\"")),
          "gamer list: transition first inside GPSPlayerList");
    const std::string once = text;
    result = AddGamerList(text, words);
    Check(!result.changed() && result.already && text == once, "gamer list: not added twice");

    GamerWords buy;
    buy.prompt_state = "RxBuyCar";
    buy.prompt_key = "RxBuyCarPrompt";
    buy.icon = 6;
    result = AddGamerList(text, buy);
    Check(result.prompt_added && !result.transition_added && Count(text, "net.gamerListChange") == 1 &&
              text.find("id=\"RxBuyCar\"") > text.find("id=\"RxVoteKick\"") &&
              text.find("expr=\"6\"", text.find("id=\"RxBuyCar\"")) != std::string::npos,
          "gamer list: a second prompt after the first, with its own button");

    std::string reversed = GamerShape(false, "\r\n");
    result = AddGamerList(reversed, words);
    Check(result.prompt_added && result.transition_added, "gamer list: either order of states works");

    std::string partial = GamerShape() + "<state id=\"RxVoteKick\"></state>";
    result = AddGamerList(partial, words);
    Check(!result.prompt_added && result.transition_added && Count(partial, "id=\"RxVoteKick\"") == 1,
          "gamer list: existing prompt not duplicated");

    for (const std::string& bad : {"", "garbage", "<scxml><state id=\"GPSPlayerList\"/></scxml>",
                                   "<scxml><state id=\"OLPL_PromptMap\"/></scxml>",
                                   "<scxml><state id=\"GPSPlayerList\"></scxml>"}) {
        text = bad;
        result = AddGamerList(text, words);
        Check(!result.changed() && text == bad, "gamer list: missing places leave it alone");
    }
}

}  // namespace

int main() {
    VinylGameShape();
    VinylModMoreRows();
    VinylMissingSavePart();
    VinylAlreadyHasOurs();
    VinylGarbage();
    PhotoBox();
    PaintRows();
    CarbonMenu();
    GamerList();
    if (g_failed) {
        std::printf("menu_xml_rules_test: %d checks, %d failed\n", g_checks, g_failed);
        return 1;
    }
    std::printf("menu_xml_rules_test: %d checks passed\n", g_checks);
    return 0;
}
