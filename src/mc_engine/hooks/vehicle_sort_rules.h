#pragma once
//
// The order the garage's "manage ride" list shows the owned cars in
// (vehicle_sort.cpp). Only the rows move: the save keeps every car in its slot.
// No guest memory here, so vehicle_sort_rules_test.cpp runs without the game.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

namespace vehicle_sort {

// The Y button goes through these in this order.
enum class Mode : int32_t {
    kGarage = 0,   // the save's own order: nothing is changed
    kRecent,       // last bought first
    kName,         // the name the row shows, A to Z
    kClass,        // A, B, C, D
    kGroup,        // 4, 3, 2, 1
    kPerformance,  // the game's own rating, best first
    kType,         // the type under the class (exotic, ...)
    kCount
};

inline constexpr const char* kLabels[] = {
    "SORT: GARAGE", "SORT: RECENT", "SORT: NAME",  "SORT: CLASS",
    "SORT: GROUP",  "SORT: PERF",   "SORT: TYPE",
};
static_assert(sizeof(kLabels) / sizeof(kLabels[0]) == size_t(Mode::kCount));

inline Mode ModeFromValue(int32_t value) {
    return value > 0 && value < int32_t(Mode::kCount) ? Mode(value) : Mode::kGarage;
}

inline Mode Next(Mode mode) {
    return Mode((int32_t(mode) + 1) % int32_t(Mode::kCount));
}

// What one owned car is sorted by; its index in the vector is its slot.
struct Car {
    std::string name;
    int32_t perf_class = 0;  // 0 = A .. 3 = D
    int32_t group = 1;       // 1 .. 4
    float rating = 0.0f;     // higher is faster
    uint32_t type = 0;
};

inline int CompareNames(const std::string& a, const std::string& b) {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const int ca = std::toupper(static_cast<unsigned char>(a[i]));
        const int cb = std::toupper(static_cast<unsigned char>(b[i]));
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
}

// A NaN rating would break the ordering std::sort needs.
inline float Rating(float r) { return r == r ? r : 0.0f; }

// Row -> slot. A car is appended when bought, so a higher slot is a later buy.
inline std::vector<uint32_t> Order(const std::vector<Car>& cars, Mode mode) {
    std::vector<uint32_t> rows(cars.size());
    for (uint32_t i = 0; i < rows.size(); ++i) rows[i] = i;
    if (mode == Mode::kGarage) return rows;
    if (mode == Mode::kRecent) {
        std::reverse(rows.begin(), rows.end());
        return rows;
    }
    std::stable_sort(rows.begin(), rows.end(), [&](uint32_t ia, uint32_t ib) {
        const Car& a = cars[ia];
        const Car& b = cars[ib];
        switch (mode) {
            case Mode::kClass:
                if (a.perf_class != b.perf_class) return a.perf_class < b.perf_class;
                break;
            case Mode::kGroup:
                if (a.group != b.group) return a.group > b.group;
                break;
            case Mode::kType:
                if (a.type != b.type) return a.type < b.type;
                break;
            default:
                break;
        }
        if (mode != Mode::kName && mode != Mode::kType && Rating(a.rating) != Rating(b.rating))
            return Rating(a.rating) > Rating(b.rating);
        return CompareNames(a.name, b.name) < 0;
    });
    return rows;
}

// The slot a row shows; the row itself when the order does not cover it.
inline uint32_t SlotOfRow(const std::vector<uint32_t>& order, uint32_t row) {
    return row < order.size() ? order[row] : row;
}

// The row that shows a slot; the slot itself when the order does not cover it.
inline uint32_t RowOfSlot(const std::vector<uint32_t>& order, uint32_t slot) {
    for (uint32_t row = 0; row < order.size(); ++row)
        if (order[row] == slot) return row;
    return slot;
}

}  // namespace vehicle_sort
