#include "rim_shop.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <format>
#include <fstream>
#include <sstream>

namespace larecomp::rim_shop {
namespace {

std::atomic<uint32_t> g_rows{0};

// A name goes into an XML attribute and into a script string.
bool PlainName(const std::string& text) {
    return !text.empty() && text.size() <= 31 &&
           std::all_of(text.begin(), text.end(), [](unsigned char c) {
               return std::isalnum(c) || c == '_';
           });
}

// The garage shows brand N of Rim.sc.xml (its Nth top-level state, whose
// `cur_tab` is N + 1) under tab N of Wheels.sc.xml. Added brands follow the
// states the menu has, which a mod's copy can add to. The shipped tabs end in a
// sixteenth that belongs to no state; the added tabs take its place.
constexpr const char* kSpareTab = "<onenter expr=\"nav.setFlashArray('tabs',15,78)\"></onenter>";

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
            std::string picture;
            const bool plain = static_cast<bool>(words >> name >> picture) && PlainName(name) &&
                               picture.find_first_of("/\\:") == std::string::npos;
            if (plain && have_brand) {
                brands.back().logo_texture = name;
                brands.back().logo = file.parent_path() / picture;
            } else {
                errors.push_back(std::format("{}/{} line {}: cannot read", mod_name, kShopFile,
                                             number));
            }
            continue;
        }
        const bool read = static_cast<bool>(words >> name >> value) && PlainName(name);
        if (read && keyword == "brand") {
            brands.push_back(Brand{name, value, {}, mod_name, {}, {}});
            have_brand = true;
        } else if (read && keyword == "rim" && have_brand) {
            brands.back().wheels.push_back(Wheel{name, value});
        } else {
            errors.push_back(std::format("{}/{} line {}: cannot read", mod_name, kShopFile,
                                         number));
        }
    }
}

size_t Merge(const std::vector<Brand>& brands, const std::vector<std::string>& catalog,
             std::string& menu, std::string& tabs, std::vector<std::string>& errors) {
    const size_t menu_end = menu.rfind("</scxml>");
    const size_t spare = tabs.find(kSpareTab);
    const std::vector<Span> existing = TopStates(menu);
    if (menu_end == std::string::npos || spare == std::string::npos || existing.empty()) {
        errors.push_back("the shop files are not the ones this build knows, no brand added");
        return 0;
    }

    std::string states, tab_lines;
    size_t listed = 0;
    uint32_t tab = static_cast<uint32_t>(existing.size());
    uint32_t longest = 0;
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
            brand.id, brand.manufacturer, tab + 1, wheels);
        tab_lines += std::format("<onenter expr=\"nav.setFlashArray('tabs',{},{})\"></onenter>",
                                 tab, brand.manufacturer);
        ++tab;
        listed += count;
        longest = std::max(longest, count);
    }
    if (listed == 0) return 0;

    menu.insert(menu_end, states);
    tabs.replace(spare, std::string(kSpareTab).size(), tab_lines);
    SetRows(longest);
    return listed;
}

void SetRows(uint32_t rows) { g_rows.store(rows, std::memory_order_relaxed); }
uint32_t Rows() { return g_rows.load(std::memory_order_relaxed); }

}  // namespace larecomp::rim_shop
