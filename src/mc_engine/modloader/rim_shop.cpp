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

// The shop's first fifteen tab slots are its brands; the sixteenth repeats the
// fifteenth and belongs to no state, so the first added brand takes it.
constexpr uint32_t kFirstFreeTab = 15;
constexpr const char* kSpareTab = "<onenter expr=\"nav.setFlashArray('tabs',15,78)\"></onenter>";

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
    if (menu_end == std::string::npos || spare == std::string::npos) {
        errors.push_back("the shop files are not the ones this build knows, no brand added");
        return 0;
    }

    std::string states, tab_lines;
    size_t listed = 0;
    uint32_t tab = kFirstFreeTab;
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
