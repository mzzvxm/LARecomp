#pragma once
// Start grid places behind the ones a race sets (race_grid_extra.cpp). Pure: no
// game memory, so race_grid_rule_test.cpp runs it on the grids of the game's races.
//
// The game's grids are rows across the road, 2, 3, 4 or 8 wide, 7 to 9 m apart, all
// facing the same way; the last row can be incomplete and the order inside a row is
// not fixed. The new places go on with that: the free columns of an incomplete last
// row, then rows behind with the same columns and the last two rows' distance. Where
// the road does not go on straight (the caller says so for each place), a column ends
// and the rest go beside the rows there are.
#include <algorithm>
#include <cmath>
#include <vector>

namespace race_grid {

struct Place {
    float x = 0, y = 0, z = 0;
    float heading = 0;  // degrees; ahead is (-sin, -cos) in x, z
};

inline constexpr float kRowGap = 2.0f;       // places closer than this along the grid share a row
inline constexpr float kColumnGap = 1.5f;    // and across it, a column
inline constexpr float kCarGap = 3.5f;       // no two places closer than this
inline constexpr float kDefaultStep = 8.5f;  // most grids of the game
inline constexpr float kDefaultColumn = 4.5f;
inline constexpr int kMaxRowsBehind = 16;
inline constexpr int kMaxOuterColumns = 3;

// `total` places: the `set` ones untouched, then new ones. `fits(from, place)` moves
// a new place to the ground and says whether a car can stand there, coming straight
// from its neighbour `from`.
template <typename Fits>
std::vector<Place> Extend(const std::vector<Place>& set, int total, Fits&& fits) {
    std::vector<Place> all = set;
    if (set.empty() || total <= int(set.size())) return all;

    const Place& first = set.front();
    const float angle = first.heading * 3.14159265f / 180.0f;
    const float ahead_x = -std::sin(angle), ahead_z = -std::cos(angle);
    const float side_x = -ahead_z, side_z = ahead_x;
    const auto along = [&](const Place& p) { return (p.x - first.x) * ahead_x + (p.z - first.z) * ahead_z; };
    const auto across = [&](const Place& p) { return (p.x - first.x) * side_x + (p.z - first.z) * side_z; };
    const auto moved = [&](Place p, float back, float side) {
        p.x += side * side_x - back * ahead_x;
        p.z += side * side_z - back * ahead_z;
        p.heading = first.heading;
        return p;
    };
    const auto is_free = [&](const Place& p) {
        return std::none_of(all.begin(), all.end(), [&](const Place& q) {
            const float dx = p.x - q.x, dz = p.z - q.z;
            return dx * dx + dz * dz < kCarGap * kCarGap;
        });
    };
    const auto done = [&] { return int(all.size()) >= total; };
    const auto add = [&](const Place& from, Place p) {
        if (!is_free(p) || !fits(from, p)) return false;
        all.push_back(p);
        return true;
    };

    // Rows, the front one first.
    std::vector<Place> sorted = set;
    std::stable_sort(sorted.begin(), sorted.end(), [&](const Place& a, const Place& b) { return along(a) > along(b); });
    std::vector<std::vector<Place>> rows;
    for (const Place& p : sorted) {
        if (rows.empty() || along(rows.back().front()) - along(p) > kRowGap) rows.emplace_back();
        rows.back().push_back(p);
    }
    float step = kDefaultStep;
    if (rows.size() > 1) step = along(rows[rows.size() - 2].front()) - along(rows.back().front());

    // The columns: those of the last row that is as wide as the widest.
    size_t widest = 0, model = 0;
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].size() >= widest) widest = rows[i].size(), model = i;
    std::vector<Place> columns = rows[model];
    if (columns.size() == 1) {
        columns.push_back(moved(columns[0], 0, kDefaultColumn));
        columns.push_back(moved(columns[0], 0, -kDefaultColumn));
    }

    // The last place of each column so far; a column nobody stands in starts from
    // the last row's nearest place.
    const float last_row = along(rows.back().front());
    std::vector<Place> column_end;
    std::vector<bool> open(columns.size(), true);
    for (const Place& c : columns) {
        const Place* nearest = &rows.back().front();
        for (const Place& p : rows.back())
            if (std::fabs(across(p) - across(c)) < std::fabs(across(*nearest) - across(c))) nearest = &p;
        const float side = across(c) - across(*nearest);
        if (std::fabs(side) < kColumnGap) {
            column_end.push_back(*nearest);
            continue;
        }
        const Place p = moved(*nearest, 0, side);
        if (!done() && add(*nearest, p)) {
            column_end.push_back(all.back());
        } else {
            column_end.push_back(moved(c, along(c) - last_row, 0));
        }
    }

    for (int row = 0; row < kMaxRowsBehind; ++row)
        for (size_t c = 0; c < columns.size() && !done(); ++c) {
            if (!open[c]) continue;
            open[c] = add(column_end[c], moved(column_end[c], step, 0));
            if (open[c]) column_end[c] = all.back();
        }

    // No road left behind: beside what there is, from the front.
    float width = kDefaultColumn;
    {
        std::vector<float> at;
        for (const Place& c : columns) at.push_back(across(c));
        std::sort(at.begin(), at.end());
        for (size_t i = 1; i < at.size(); ++i)
            if (at[i] - at[i - 1] > kCarGap) width = i == 1 ? at[i] - at[i - 1] : std::min(width, at[i] - at[i - 1]);
    }
    for (int outer = 0; outer < kMaxOuterColumns && !done(); ++outer) {
        const std::vector<Place> now = all;
        for (const Place& p : now)
            for (const float side : {width, -width})
                if (!done()) add(p, moved(p, 0, side));
    }

    // Nothing fits any more: straight behind all the same, on the last known height.
    for (int row = 0; !done(); ++row)
        for (size_t c = 0; c < columns.size() && !done(); ++c) {
            const Place p = moved(column_end[c], step * float(row + 1), 0);
            if (is_free(p) || row > 2 * kMaxRowsBehind) all.push_back(p);
        }
    return all;
}

}  // namespace race_grid
