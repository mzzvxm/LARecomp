// Checks vehicle_sort_rules.h without the game (exit 0 = passed):
//   cmake --build <build dir> --target larecomp_vehicle_sort_rules_test, then run
//   <build dir>/larecomp_vehicle_sort_rules_test.

#include "vehicle_rename_rules.h"
#include "vehicle_sort_rules.h"

#include <cstdio>
#include <limits>

namespace {

using namespace vehicle_sort;

int g_failed = 0;
int g_checked = 0;

void Check(bool ok, const char* what) {
    ++g_checked;
    if (ok) return;
    ++g_failed;
    std::printf("FAILED: %s\n", what);
}

bool Is(const std::vector<uint32_t>& got, std::initializer_list<uint32_t> want) {
    return got == std::vector<uint32_t>(want);
}

}  // namespace

int main() {
    //                    name      class group rating type
    const std::vector<Car> cars = {
        {"95 RX7", 1, 2, 0.50f, 3},
        {"2008 R8", 0, 4, 0.70f, 1},
        {"07 db9", 0, 3, 0.80f, 1},
        {"07 DB9", 3, 1, 0.10f, 2},
    };

    Check(Is(Order(cars, Mode::kGarage), {0, 1, 2, 3}), "garage order is the save's");
    Check(Is(Order(cars, Mode::kRecent), {3, 2, 1, 0}), "recent is the last slot first");
    Check(Is(Order(cars, Mode::kName), {2, 3, 1, 0}), "name ignores case, ties keep the slot order");
    Check(Is(Order(cars, Mode::kClass), {2, 1, 0, 3}), "class A first, faster first inside it");
    Check(Is(Order(cars, Mode::kGroup), {1, 2, 0, 3}), "group 4 first");
    Check(Is(Order(cars, Mode::kPerformance), {2, 1, 0, 3}), "performance best first");
    Check(Is(Order(cars, Mode::kType), {2, 1, 3, 0}), "type, then name");

    std::vector<Car> bad = cars;
    bad[0].rating = std::numeric_limits<float>::quiet_NaN();
    Check(Order(bad, Mode::kPerformance).size() == bad.size(), "a NaN rating still sorts");
    Check(Order({}, Mode::kName).empty(), "no cars, no rows");

    for (int32_t m = 0; m < int32_t(Mode::kCount); ++m) {
        const auto order = Order(cars, Mode(m));
        for (uint32_t row = 0; row < order.size(); ++row)
            Check(RowOfSlot(order, SlotOfRow(order, row)) == row, "row -> slot -> row");
    }
    Check(SlotOfRow({}, 7) == 7 && RowOfSlot({}, 7) == 7, "no order = the game's own indices");

    Check(ModeFromValue(-1) == Mode::kGarage && ModeFromValue(99) == Mode::kGarage,
          "a value out of range is the garage order");
    Check(Next(Mode::kType) == Mode::kGarage, "the last mode goes back to the first");

    // The names a car may be given.
    using vehicle_rename::Clean;
    Check(Clean("  My R8  ") == "My R8", "spaces at the ends go");
    Check(Clean("<b>R8</b> 100%") == "bR8/b 100", "markup characters go");
    Check(Clean("   ").empty() && Clean("").empty(), "nothing left = keep the old name");
    Check(Clean(std::string(60, 'a')).size() == vehicle_rename::kNameBytes - 1, "cut to the field");
    Check(Clean("S\xc3\xa3o 99 \"DUB\"") == "So 99 \"DUB\"", "only ASCII");

    std::printf("%d checks, %d failed\n", g_checked, g_failed);
    return g_failed ? 1 : 0;
}
