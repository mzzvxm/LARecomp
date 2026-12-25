// race_grid_rule.h on the shapes of the game's start grids. With a file argument it also runs every
// grid of the file: one per line, "name n x y z heading ...".
#include "race_grid_rule.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>

using race_grid::Extend;
using race_grid::Place;

namespace {
int g_failed = 0;
void Check(bool ok, const std::string& what) {
    if (!ok) ++g_failed, std::printf("FAILED: %s\n", what.c_str());
}

// Rows of `wide` places 4.5 m apart, 8.5 m behind each other, turned by `heading`.
std::vector<Place> Rows(int count, int wide, float heading) {
    const float a = heading * 3.14159265f / 180.0f;
    std::vector<Place> out;
    for (int i = 0; i < count; ++i) {
        const float side = 4.5f * float(i % wide), back = 8.5f * float(i / wide);
        out.push_back({100 + side * std::cos(a) + back * std::sin(a), 10,
                       200 - side * std::sin(a) + back * std::cos(a), heading});
    }
    return out;
}

float Closest(const std::vector<Place>& all) {
    float best = 1e9f;
    for (size_t i = 0; i < all.size(); ++i)
        for (size_t j = i + 1; j < all.size(); ++j)
            best = std::min(best, std::hypot(all[i].x - all[j].x, all[i].z - all[j].z));
    return best;
}

float Depth(const std::vector<Place>& all) {
    const float a = all[0].heading * 3.14159265f / 180.0f;
    float deepest = 0;
    for (const Place& p : all)
        deepest = std::max(deepest, (p.x - all[0].x) * std::sin(a) + (p.z - all[0].z) * std::cos(a));
    return deepest;
}

bool Same(const std::vector<Place>& all, const std::vector<Place>& set) {
    for (size_t i = 0; i < set.size(); ++i)
        if (all[i].x != set[i].x || all[i].y != set[i].y || all[i].z != set[i].z) return false;
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    const auto always = [](const Place&, Place&) { return true; };
    const auto never = [](const Place&, Place&) { return false; };

    for (const float heading : {0.0f, 37.0f, -90.0f, 180.0f}) {
        const std::string at = " at " + std::to_string(int(heading));
        for (const auto& [count, wide, depth] : {std::tuple{16, 4, 7 * 8.5f}, {16, 2, 15 * 8.5f}, {16, 3, 10 * 8.5f},
                                                 {8, 2, 15 * 8.5f}, {16, 8, 3 * 8.5f}, {1, 1, 10 * 8.5f}}) {
            const std::vector<Place> set = Rows(count, wide, heading);
            const std::vector<Place> all = Extend(set, 31, always);
            const std::string name = std::to_string(count) + " in rows of " + std::to_string(wide) + at;
            Check(all.size() == 31, name + ": 31 places");
            Check(Same(all, set), name + ": the race's own places stay");
            Check(Closest(all) > 4.4f, name + ": no two cars closer than a column");
            Check(std::fabs(Depth(all) - depth) < 0.1f, name + ": as deep as its rows");
        }
        // 3+3+3+3+3+1: the two free places of the last row come first.
        const std::vector<Place> odd = Extend(Rows(16, 3, heading), 18, always);
        Check(std::fabs(Depth(odd) - 5 * 8.5f) < 0.1f, "last row filled first" + at);

        const std::vector<Place> none = Extend(Rows(16, 4, heading), 31, never);
        Check(none.size() == 31 && Closest(none) > 4.4f, "places even where nothing fits" + at);

        // A wall two rows behind the grid: the rest stand beside it.
        const std::vector<Place> set = Rows(16, 4, heading);
        const auto wall = [&](const Place&, Place& p) { return Depth({set[0], p}) < 5.5f * 8.5f; };
        const std::vector<Place> beside = Extend(set, 31, wall);
        Check(beside.size() == 31 && Depth(beside) < 5.5f * 8.5f && Closest(beside) > 4.4f, "beside the grid" + at);
    }
    Check(Extend({}, 31, always).empty(), "no places set, none made");
    Check(Extend(Rows(16, 4, 0), 16, always).size() == 16, "16 stay 16");

    if (argc > 1) {
        std::ifstream file(argv[1]);
        std::string line;
        int grids = 0;
        while (std::getline(file, line)) {
            std::istringstream in(line);
            std::string name;
            int n = 0;
            in >> name >> n;
            std::vector<Place> set(static_cast<size_t>(n));
            for (Place& p : set) in >> p.x >> p.y >> p.z >> p.heading;
            const std::vector<Place> all = Extend(set, 31, always);
            ++grids;
            const float before = n > 1 ? Closest(set) : 99, after = Closest(all);
            if (all.size() != 31 || !Same(all, set) || after < std::min(before, 3.5f) - 0.01f || Depth(all) > 140)
                std::printf("LOOK %s n=%d closest %.1f was %.1f depth %.0f was %.0f\n", name.c_str(), n, after, before,
                            Depth(all), Depth(set));
        }
        std::printf("%d grids of the file\n", grids);
    }
    std::printf(g_failed ? "%d checks failed\n" : "race_grid_rule: all checks passed\n", g_failed);
    return g_failed != 0;
}
