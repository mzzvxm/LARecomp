#include "rim_shop.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cctype>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string_view>

namespace larecomp::rim_shop {
namespace {

std::atomic<uint32_t> g_rows{0};
std::atomic<uint32_t> g_tabs{0};

// A name goes into an XML attribute and into a script string.
bool PlainName(const std::string& text) {
    return !text.empty() && text.size() <= 31 &&
           std::all_of(text.begin(), text.end(), [](unsigned char c) {
               return std::isalnum(c) || c == '_';
           });
}

// The garage shows brand N of Rim.sc.xml (its Nth top-level state, whose
// `cur_tab` is N + 1) under tab N of the RimSelectMenu state of Wheels.sc.xml,
// a `nav.setFlashArray('tabs',N,<logo>)` each. The two files can come from two
// mods -- one adding brand states of its own, the other a tab of its own -- so
// the tabs are written again from the states: the shipped copies have fifteen
// brands and a sixteenth tab that belongs to none, and a mod's copies need not.
constexpr uint32_t kSpareLogo = 78;  // the shipped spare tab's logo
constexpr std::string_view kTabCall = "nav.setFlashArray('tabs',";

struct Span {
    size_t begin = 0, end = 0;
};

// The top-level states of `text`, comments skipped.
std::vector<Span> TopStates(const std::string& text) {
    std::vector<Span> states;
    int depth = 0;
    for (size_t at = 0; at < text.size();) {
        if (text.compare(at, 4, "<!--") == 0) {
            const size_t close = text.find("-->", at + 4);
            if (close == std::string::npos) break;
            at = close + 3;
        } else if (text.compare(at, 7, "</state") == 0) {
            if (--depth == 0 && !states.empty()) states.back().end = text.find('>', at) + 1;
            at += 7;
        } else if (text.compare(at, 6, "<state") == 0 &&
                   (text[at + 6] == '>' || std::isspace(static_cast<unsigned char>(text[at + 6])))) {
            // The root is <scxml>, so a brand is a state with no state around it.
            if (depth++ == 0) states.push_back(Span{at, std::string::npos});
            at += 6;
        } else {
            ++at;
        }
    }
    if (!states.empty() && states.back().end == std::string::npos) states.pop_back();
    return states;
}

// Whether `at` lies inside a comment of `text`.
bool InComment(const std::string& text, size_t at) {
    const size_t open = text.rfind("<!--", at);
    if (open == std::string::npos) return false;
    const size_t close = text.find("-->", open);
    return close == std::string::npos || close > at;
}

// The number in the first live `<data name="fs_mfr" ... expr="N">` of `state`.
std::optional<uint32_t> Logo(const std::string& text, const Span& state) {
    for (size_t at = text.find("\"fs_mfr\"", state.begin); at < state.end;
         at = text.find("\"fs_mfr\"", at + 1)) {
        if (InComment(text, at)) continue;
        const size_t expr = text.find("expr=\"", at);
        if (expr >= state.end) return std::nullopt;
        uint32_t value = 0;
        const char* first = text.data() + expr + 6;
        const auto [last, error] = std::from_chars(first, text.data() + state.end, value);
        if (error == std::errc() && last != first) return value;
        return std::nullopt;
    }
    return std::nullopt;
}

// The live tab lines of the RimSelectMenu state, taken out of `tabs`: their
// numbers by slot, and where the first one stood. False when there is no such
// state or it has no tab.
bool TakeTabs(std::string& tabs, std::map<uint32_t, uint32_t>& logos, size_t& insert_at) {
    const size_t menu = tabs.find("id=\"RimSelectMenu\"");
    if (menu == std::string::npos) return false;
    size_t block_end = tabs.find("<state", tabs.find('>', menu));
    if (block_end == std::string::npos) block_end = tabs.size();
    insert_at = std::string::npos;
    for (size_t call = tabs.find(kTabCall, menu); call < block_end;
         call = tabs.find(kTabCall, call + 1)) {
        if (InComment(tabs, call)) continue;
        const size_t open = tabs.rfind("<onenter", call);
        const size_t close = tabs.find("</onenter>", call);
        if (open == std::string::npos || close == std::string::npos || close > block_end) continue;
        uint32_t slot = 0, logo = 0;
        const char* at = tabs.data() + call + kTabCall.size();
        const char* end = tabs.data() + close;
        const auto first = std::from_chars(at, end, slot);
        if (first.ec != std::errc() || first.ptr == end || *first.ptr != ',') continue;
        if (std::from_chars(first.ptr + 1, end, logo).ec != std::errc()) continue;
        logos[slot] = logo;
        // The element and the blank before it, so the block keeps its shape.
        size_t from = open;
        while (from > 0 && (tabs[from - 1] == ' ' || tabs[from - 1] == '\t')) --from;
        if (from > 0 && tabs[from - 1] == '\n') --from;
        if (from > 0 && tabs[from - 1] == '\r') --from;
        const size_t to = close + std::string_view("</onenter>").size();
        tabs.erase(from, to - from);
        block_end -= to - from;
        call = from;
        if (insert_at == std::string::npos) insert_at = from;
    }
    return insert_at != std::string::npos;
}

}  // namespace

void Parse(const std::filesystem::path& file, const std::string& mod_name,
           std::vector<Brand>& brands, std::vector<std::string>& errors) {
    std::ifstream input(file);
    std::string line;
    bool have_brand = false;
    for (int number = 1; std::getline(input, line); ++number) {
        std::istringstream words(line);
        std::string keyword, name;
        uint32_t value = 0;
        if (!(words >> keyword) || keyword[0] == '#') continue;
        if (keyword == "logo") {
            // The picture is the last word; one before it is a bitmap's name.
            std::string picture, word;
            size_t count = 0;
            for (; words >> word; ++count) picture = word;
            const bool plain = count >= 1 && count <= 2 &&
                               picture.find_first_of("/\\:") == std::string::npos;
            if (plain && have_brand) {
                brands.back().logo = file.parent_path() / picture;
            } else {
                errors.push_back(std::format("{}/{} line {}: cannot read", mod_name, kShopFile,
                                             number));
            }
            continue;
        }
        const bool read = static_cast<bool>(words >> name >> value) && PlainName(name);
        if (read && keyword == "brand") {
            brands.push_back(Brand{name, value, {}, mod_name, {}});
            have_brand = true;
        } else if (read && keyword == "rim" && have_brand) {
            std::string label;
            std::getline(words >> std::ws, label);
            while (!label.empty() && std::isspace(static_cast<unsigned char>(label.back())))
                label.pop_back();
            brands.back().wheels.push_back(Wheel{name, value, label});
        } else {
            errors.push_back(std::format("{}/{} line {}: cannot read", mod_name, kShopFile,
                                         number));
        }
    }
}

size_t Merge(const std::vector<Brand>& brands, const std::vector<std::string>& catalog,
             std::string& menu, std::string& tabs, std::vector<std::string>& errors) {
    const size_t menu_end = menu.rfind("</scxml>");
    const std::vector<Span> existing = TopStates(menu);
    std::string new_tabs = tabs;
    std::map<uint32_t, uint32_t> tab_logos;
    size_t insert_at = 0;
    if (menu_end == std::string::npos || existing.empty() ||
        !TakeTabs(new_tabs, tab_logos, insert_at)) {
        errors.push_back("the shop files are not the ones this build knows, no brand added");
        return 0;
    }

    // One tab per brand already in the menu, its logo the brand's own.
    const bool crlf = tabs.find("\r\n") != std::string::npos;
    const std::string line_start = std::string(crlf ? "\r\n" : "\n") + "    ";
    const auto tab_line = [&](uint32_t slot, uint32_t logo) {
        return std::format("{}<onenter expr=\"nav.setFlashArray('tabs',{},{})\"></onenter>",
                           line_start, slot, logo);
    };
    std::string tab_lines;
    for (uint32_t slot = 0; slot < existing.size(); ++slot) {
        const std::optional<uint32_t> own = Logo(menu, existing[slot]);
        const auto listed_logo = tab_logos.find(slot);
        tab_lines += tab_line(slot, own ? *own
                                        : listed_logo != tab_logos.end() ? listed_logo->second
                                                                         : kSpareLogo);
    }

    std::string states;
    size_t listed = 0;
    uint32_t tab = static_cast<uint32_t>(existing.size());
    uint32_t longest = 0;
    // An id names a state, so it is taken once, whoever wrote it.
    const auto free_id = [&](const std::string& id) {
        std::string name = id;
        for (int n = 2; menu.find("id=\"rim_" + name + "\"") != std::string::npos ||
                        states.find("id=\"rim_" + name + "\"") != std::string::npos; ++n)
            name = std::format("{}_{}", id, n);
        return name;
    };
    for (const Brand& brand : brands) {
        std::string wheels;
        uint32_t count = 0;
        for (const Wheel& wheel : brand.wheels) {
            const auto it = std::find(catalog.begin(), catalog.end(), wheel.name);
            if (it == catalog.end()) {
                errors.push_back(std::format("{}: {} is in no wheel list", brand.mod_name,
                                             wheel.name));
                continue;
            }
            wheels += std::format(
                "    <state>\r\n"
                "      <onenter expr=\"garage.InstallRimOnVehicle()\"></onenter>\r\n"
                "      <data name=\"fs_text1\" expr=\"'{}'\"></data>\r\n"
                "      <data name=\"fs_text2\" expr=\"{}\"></data>\r\n"
                "      <data name=\"price\" expr=\"{}\"></data>\r\n"
                "      <data name=\"index\" expr=\"{}\"></data>\r\n"
                "    </state>\r\n",
                wheel.name, wheel.price, wheel.price, it - catalog.begin());
            ++count;
        }
        if (count == 0) continue;
        states += std::format(
            "  <state id=\"rim_{}\">\r\n"
            "    <data name=\"fs_template\" expr=\"47\"></data>\r\n"
            "    <data name=\"fs_iconID\" expr=\"10\"></data>\r\n"
            "    <data name=\"fs_List_max\" expr=\"4\"></data>\r\n"
            "    <onenter expr=\"garage.CheckPurchasedWheelPart(0)\"></onenter>\r\n"
            "    <data name=\"fs_mfr\" expr=\"{}\"></data>\r\n"
            "    <onenter expr=\"nav.setFlashVar('cur_tab',{})\"></onenter>\r\n"
            "{}  </state>\r\n",
            free_id(brand.id), brand.manufacturer, tab + 1, wheels);
        tab_lines += tab_line(tab, brand.manufacturer);
        ++tab;
        listed += count;
        longest = std::max(longest, count);
    }
    if (listed == 0) return 0;

    menu.insert(menu_end, states);
    new_tabs.insert(insert_at, tab_lines);
    tabs = std::move(new_tabs);
    SetRows(longest);
    SetTabs(tab);
    return listed;
}

void SetRows(uint32_t rows) { g_rows.store(rows, std::memory_order_relaxed); }
uint32_t Rows() { return g_rows.load(std::memory_order_relaxed); }

void SetTabs(uint32_t tabs) { g_tabs.store(tabs, std::memory_order_relaxed); }
uint32_t Tabs() { return g_tabs.load(std::memory_order_relaxed); }

}  // namespace larecomp::rim_shop
