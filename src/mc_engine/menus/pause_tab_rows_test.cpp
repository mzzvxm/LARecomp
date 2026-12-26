#include "menu_items.h"
#include "pause_tab_rows.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <initializer_list>
#include <string_view>
#include <vector>

namespace {

// Model the guest list contract: a row can have one parent, and appending
// a row that already has a parent does nothing.
enum : uint32_t {
    kAbsent, kMap, kInventory, kJournal, kCompass, kWeather, kLantern,
    kMedal, kRibbon, kBadge, kStamp, kRowCount,
};

struct Lists {
    std::array<std::vector<uint32_t>, kRowCount> rows;
    std::array<uint32_t, kRowCount> parents{};

    void Detach(uint32_t row) {
        if (const uint32_t parent = parents[row]) {
            std::erase(rows[parent], row);
            parents[row] = kAbsent;
        }
    }

    void Append(uint32_t tab, uint32_t row) {
        if (!row || parents[row]) return;
        rows[tab].push_back(row);
        parents[row] = tab;
    }

    void Place(uint32_t tab, uint32_t stamp = kStamp) {
        mcla_menu::PlacePauseTabRows(
            tab, kBadge, stamp,
            [this](uint32_t row) { Detach(row); },
            [this](uint32_t parent, uint32_t row) { Append(parent, row); });
    }

    void InsertAfter(uint32_t above, uint32_t row) {
        const uint32_t parent = parents[above];
        if (!parent || parents[row]) return;
        auto& list = rows[parent];
        list.insert(std::ranges::find(list, above) + 1, row);
        parents[row] = parent;
    }

    void Online(uint32_t tab, uint32_t anchor, uint32_t first, uint32_t second, bool online) {
        mcla_menu::PlaceOnlineRows(
            tab, anchor, {first, second}, online,
            [this](uint32_t row) { Detach(row); },
            [this](uint32_t parent, uint32_t row) { Append(parent, row); },
            [this](uint32_t above, uint32_t row) { InsertAfter(above, row); });
    }

    bool HasRows(uint32_t tab, std::initializer_list<uint32_t> expected) const {
        return std::ranges::equal(rows[tab], expected) &&
               std::ranges::all_of(expected, [&](uint32_t row) { return parents[row] == tab; });
    }
};

}  // namespace

int main() {
    Lists lists;
    lists.Append(kMap, kCompass);
    lists.Append(kMap, kWeather);
    lists.Append(kMap, kLantern);
    lists.Append(kInventory, kMedal);
    lists.Append(kInventory, kBadge);
    lists.Append(kInventory, kRibbon);

    int failures = 0;
    const auto check = [&](bool ok, const char* name) {
        if (!ok) {
            std::printf("FAIL: %s\n", name);
            ++failures;
        }
    };

    auto retry = lists;
    retry.Place(kMap, kAbsent);
    check(retry.HasRows(kMap, {kCompass, kWeather, kLantern, kBadge}),
          "the first list is usable when the new row is unavailable");
    retry.Place(kMap);
    check(retry.HasRows(kMap, {kCompass, kWeather, kLantern, kBadge, kStamp}),
          "the new row can be placed on a retry using the same lists");

    lists.Place(kMap);
    check(lists.HasRows(kMap, {kCompass, kWeather, kLantern, kBadge, kStamp}),
          "the first complete placement preserves order and appends the new row");
    check(lists.HasRows(kInventory, {kMedal, kRibbon}),
          "moving a middle row preserves both of its former siblings");
    lists.Place(kMap);
    check(lists.HasRows(kMap, {kCompass, kWeather, kLantern, kBadge, kStamp}),
          "a second placement ends with the same two rows in the same order");

    lists.Detach(kBadge);
    lists.Place(kJournal);
    check(lists.HasRows(kJournal, {kBadge, kStamp}),
          "an unattached row and a reusable row can move into an empty list");
    check(lists.HasRows(kMap, {kCompass, kWeather, kLantern}),
          "the previous list keeps its original rows in order");
    check(lists.HasRows(kInventory, {kMedal, kRibbon}),
          "the unrelated list keeps its rows");

    Lists room;
    room.Append(kMap, kCompass);
    room.Append(kMap, kWeather);
    room.Append(kMap, kLantern);
    room.Online(kMap, kWeather, kMedal, kRibbon, false);
    check(room.HasRows(kMap, {kCompass, kWeather, kLantern}), "offline the online rows are not on the tab");
    room.Online(kMap, kWeather, kMedal, kRibbon, true);
    check(room.HasRows(kMap, {kCompass, kWeather, kMedal, kRibbon, kLantern}),
          "online they are below the anchor, in order");
    room.Online(kMap, kWeather, kMedal, kRibbon, true);
    check(room.HasRows(kMap, {kCompass, kWeather, kMedal, kRibbon, kLantern}), "a second pause changes nothing");
    room.Online(kMap, kLantern, kAbsent, kRibbon, true);
    check(room.HasRows(kMap, {kCompass, kWeather, kMedal, kLantern, kRibbon}),
          "a row that could not be made is skipped, and the last row can be the anchor");
    room.Online(kMap, kAbsent, kMedal, kRibbon, true);
    check(room.HasRows(kMap, {kCompass, kWeather, kLantern, kMedal, kRibbon}), "with no anchor they go to the end");
    room.Online(kMap, kWeather, kMedal, kRibbon, false);
    check(room.HasRows(kMap, {kCompass, kWeather, kLantern}) && !room.parents[kMedal] && !room.parents[kRibbon],
          "leaving the room takes them off the tab");

    using namespace mcla_menu;
    static constexpr double kValues[] = {1.0, 2.0};
    constexpr ItemDef kPage[] = {
        Dbl("A", "first", "FIRST: ", kValues, 2, "%g"),
        Submenu("B", "OTHER PAGE", "OtherMenu"),
        Bool("C", "second", "SECOND: "),
        Action("D", kActionResetChaseCamera),
    };
    std::vector<std::string_view> reset;
    ForEachPageSetting(kPage, 4, [&](const char* name) { reset.push_back(name); });
    check(reset == std::vector<std::string_view>{"first", "second"},
          "RESET changes the page's own settings, not the menu another row opens");

    if (!failures) std::puts("pause_tab_rows_test: PASS");
    return failures != 0;
}
