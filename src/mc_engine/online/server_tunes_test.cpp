// Check of server_tunes_rules.h (exit 0 = passed): which files of a server's mods count, and what is taken from them.
#include "server_tunes_rules.h"

#include <cstdio>

namespace {

using namespace larecomp;
using namespace larecomp::server_tunes;

int g_checks = 0, g_failures = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (ok) return;
    ++g_failures;
    std::printf("FAILED: %s\n", what);
}

browser::ServerFile File(const std::string& mod, const std::string& path, const std::string& data) {
    return {mod, {path, data.size(), 0, false}, data};
}

std::string Entry(const std::string& car, int level, const std::string& performance) {
    return "sample\r\n{\r\n\tname " + car + "\r\n\tmod " + std::to_string(level) + "\r\n\tperformance " + performance +
           "\r\n\tspeed 0.5\r\n}\r\n";
}

void Paths() {
    Check(CarOfTune("files/resources/vehicle/vp_x/vp_x.xct") == "vp_x", "a physics file");
    Check(CarOfTune("Files/Resources/Vehicle/VP_X/vp_x.XCT") == "vp_x", "in any case");
    for (const char* path : {"resources/vehicle/vp_x/vp_x.xct", "files/resources/vehicle/vp_x/vp_y.xct",
                             "files/resources/vehicle/vp_x.xct", "files/resources/vehicle//.xct",
                             "files/resources/vehicle/vp_x/sub/vp_x.xct", "vehicles/vp_x/vp_x.xct",
                             "files/resources/vehicle/vp_x/vp_x.xct.bak", "files/resources/vehicle/vp_x/vp_x.xspm",
                             "files/resources/vehicle/a_name_longer_than_the_game_takes/a_name_longer_than_the_game_takes.xct", ""})
        Check(CarOfTune(path).empty(), path);
    Check(IsSampleList("files/tune/vehicle/car_performance_sample_4.lst"), "a sample list");
    Check(!IsSampleList("tune/vehicle/car_performance_sample_4.lst"), "a sample list outside files/");
}

void Limits() {
    const std::string tune = "files/resources/vehicle/vp_x/vp_x.xct";
    Budget budget;
    Check(budget.Take(tune, 32784), "a file of the usual size");
    Check(!budget.Take(tune, 0) && !budget.Take(tune, kMaxFileBytes + 1) && !budget.Take(tune, UINT64_MAX), "sizes out of range");
    Check(!budget.Take("vehicles/vp_x/body.glb", 100), "a file of another kind");
    int taken = 0;
    while (taken < 1000 && budget.Take(tune, kMaxFileBytes)) ++taken;
    Check(uint64_t(taken) == (kMaxTotalBytes - 32784) / kMaxFileBytes, "the total is held");
    Budget many;
    for (taken = 0; taken < 5000 && many.Take(tune, 1); ++taken) {}
    Check(taken == kMaxFiles, "the number is held");
}

void Ratings() {
    const std::string list = "files/tune/vehicle/car_performance_sample_0.lst";
    const std::string all = Entry("VP_X", 0, "0.4") + Entry("vp_x", 50, "0.5") + Entry("vp_x", 100, "0.6");
    const auto rate = [&](const std::string& text, const std::string& mod = "a") { return RatingOf("vp_x", "a", {File(mod, list, text)}); };
    Check(rate(all).complete() && rate(all).find(0)->performance == 0.4f, "a rating");
    Check(rate(Entry("vp_x", 0, "0.9") + all).find(0)->performance == 0.9f, "the first entry counts, as in the game");
    Check(!rate(all, "b").complete(), "another mod's list");
    Check(rate(Entry("vp_x", 0, "0.4") + Entry("vp_x", 50, "0.5")) == stock_physics::Samples{}, "a level missing");
    Check(!rate(Entry("vp_x", 0, "nan") + Entry("vp_x", 50, "0.5") + Entry("vp_x", 100, "0.6")).complete(), "no number");
    Check(!rate(Entry("vp_y", 0, "0.4") + Entry("vp_y", 50, "0.5") + Entry("vp_y", 100, "0.6")).complete(), "another car");
}

void Same() {
    const Tunes one{{"vp_x", {"a", {1, 2}, {}}}};
    Tunes other = one;
    Check(SameTunes(one, other), "the same");
    other["vp_x"].data[1] = 3;
    Check(!SameTunes(one, other) && !SameTunes(one, {}), "not the same");
    other = one;
    other["vp_x"].rating.at[0] = {0, 0.5f, 0.5f};
    Check(!SameTunes(one, other), "another rating");
}

}  // namespace

int main() {
    Paths();
    Limits();
    Ratings();
    Same();
    std::printf("%d check(s), %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
