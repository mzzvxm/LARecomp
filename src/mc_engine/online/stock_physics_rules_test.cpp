// Check of stock_physics_rules.h, no game needed. Two made up physics files go through the comparison and back; with a
// folder of the player's own unpacked files as the argument (<folder>/<car>/<car>.xct), every one of those does too.
#include "stock_physics_rules.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

namespace {

using namespace larecomp::stock_physics;
using Bytes = std::vector<uint8_t>;

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAILED: %s\n", what.c_str());
    }
}

constexpr uint32_t kType = 0x50000000u;

// A file with every object apart from the others and every byte that is no pointer or count set from `seed`.
Bytes MakeFile(uint32_t seed) {
    Bytes file(0x10000);
    uint32_t state = seed;
    for (uint8_t& byte : file) byte = static_cast<uint8_t>((state = state * 1103515245u + 12345u) >> 16);
    uint32_t next = 0x400;
    const auto point = [&](uint32_t from, uint32_t size = 0x180) {
        const uint32_t at = next;
        Store(file.data() + from, 4, kType + at);
        next += size;
        return at;
    };
    for (const Root& root : kRoots) {
        const Field& last = root.fields.back();
        const uint32_t object = point(root.slot, std::max<uint32_t>(0x180, last.at + last.size * last.count));
        if (root.sim)
            for (const Part& part : kSimParts) point(object + part.slot);
    }
    const uint32_t table = point(kUpgradeTable);
    for (const Upgrades& upgrades : kUpgrades) {
        point(table + upgrades.slot);
        Store(file.data() + table + upgrades.slot + 4, 2, 2);
    }
    return file;
}

size_t Differences(const Bytes& a, const Bytes& b) {
    size_t count = 0;
    for (size_t i = 0; i < a.size(); ++i) count += a[i] != b[i];
    return count;
}

void CheckSwap(const std::string& what, const Bytes& stock, const Bytes& mod) {
    Bytes own = stock, from = stock, loaded = mod;
    const FileImage stock_image{from}, own_image{own}, image{loaded};
    Check(!Compare(own_image, kType, stock_image, kType), what + ": a file differs from itself");

    const Plan plan = Compare(image, kType, stock_image, kType);
    Check(plan.missing == 0, what + ": values missing");
    Check(Write(image, kType, plan, true) == 0, what + ": values lost");
    Check(!Compare(image, kType, stock_image, kType), what + ": still not stock after the write");
    const Bytes online = loaded;
    Write(image, kType, plan, true);
    Check(loaded == online, what + ": writing twice changes something");
    Check(Differences(loaded, mod) != 0 || !plan, what + ": nothing was written");
    Write(image, kType, plan, false);
    Check(loaded == mod, what + ": the mod does not come back");
}

void CheckMadeUp() {
    const Bytes a = MakeFile(1), b = MakeFile(2);
    CheckSwap("made up files", a, b);

    // What fits the model stays the mod's.
    Bytes stock = a, mod = b;
    const FileImage stock_image{stock}, image{mod};
    const Plan plan = Compare(image, kType, stock_image, kType);
    for (const uint16_t at : {32, 96, 320, 324, 328, 332, 336, 64, 80})
        for (const Change& change : plan.changes)
            Check(!(change.place.first == 104 && change.place.second == 0 && change.place.at == at),
                  "a value that fits the model is changed");

    // The filled values are part of the plan once both sides are known, and go back too.
    Plan filled;
    const Filled theirs = ReadFilled(image, kType), ours = ReadFilled(stock_image, kType);
    AddFilled(filled, theirs, ours);
    Check(!filled.changes.empty(), "filled values are not in the plan");
    Write(image, kType, filled, true);
    Check(ReadFilled(image, kType) == ours, "filled values are not stock");
    Write(image, kType, filled, false);
    Check(ReadFilled(image, kType) == theirs, "filled values do not come back");

    // A file cut short, a pointer out of it and a table with too many records do not read outside.
    Bytes broken = b;
    Store(broken.data() + 104, 4, 0xDEADBEEFu);
    Store(broken.data() + 108, 4, 0x5000FFFEu);
    const Plan partial = Compare(FileImage{broken}, kType, stock_image, kType);
    Check(partial.missing != 0, "missing values are not counted");
    Check(Write(FileImage{broken}, kType, partial, true) == 0, "a plan holds values that were missing");
    Bytes shorter(b.begin(), b.begin() + 64);
    Check(Compare(FileImage{shorter}, kType, stock_image, kType).changes.empty(), "a cut file has values");
    const uint32_t table = Load(a.data() + kUpgradeTable, 4) - kType;
    const uint32_t first_count = table + kUpgrades[0].slot + 4;
    const uint32_t first_records = Load(a.data() + first_count - 4, 4) - kType;

    // Levels the game does not have are cut off by the count, and come back.
    Bytes longer = b;
    Store(longer.data() + first_count, 2, 3);
    CheckSwap("one level more", a, longer);
    {
        Bytes loaded = longer;
        const FileImage more{loaded};
        Write(more, kType, Compare(more, kType, stock_image, kType), true);
        Check(UpgradeCount(more, kType, kUpgrades[0]) == 2, "the extra level is still there");
    }
    // For fewer levels than the game has there is no room: what follows them is not touched.
    Bytes fewer = b;
    Store(fewer.data() + first_count, 2, 1);
    {
        const Bytes before = fewer;
        const FileImage less{fewer};
        const Plan plan_less = Compare(less, kType, stock_image, kType);
        Check(plan_less.missing == kUpgrades[0].record / 2u, "a level less is not counted as missing");
        Write(less, kType, plan_less, true);
        const uint32_t end = first_records + kUpgrades[0].record;
        Check(std::equal(before.begin() + end, before.begin() + end + kUpgrades[0].record, fewer.begin() + end),
              "a write past the levels of the file");
        Check(UpgradeCount(less, kType, kUpgrades[0]) == 1, "the count grew past the levels of the file");
    }

    Bytes full = a;
    Store(full.data() + table + 12 + 4, 2, 0xFFFF);
    Check(Compare(image, kType, FileImage{full}, kType).missing == 0, "a wild record count is followed");
}

// The same with as many upgrade records as the game's files have.
Bytes MakeWhole(uint32_t seed) {
    Bytes file = MakeFile(seed);
    const uint32_t table = Load(file.data() + kUpgradeTable, 4) - kType;
    for (const Upgrades& upgrades : kUpgrades) Store(file.data() + table + upgrades.slot + 4, 2, upgrades.least);
    return file;
}

// A loaded file goes from any of the mod's, the game's and the server's values to any other, by either way.
void CheckThreeSides(const std::string& what, const Bytes& game, const Bytes& server, const Bytes& mod) {
    Bytes game_file = game, server_file = server, loaded = mod;
    const FileImage game_image{game_file}, server_image{server_file}, image{loaded};
    // The server's side is worked out from a copy, as the loaded file may be on another side by then.
    Bytes copy = CopyPhysics(image, kType);
    const FileImage own{copy};
    const Plan from_copy = Compare(own, kType, image, kType);
    Check(!from_copy && !from_copy.missing, what + ": the copy differs from the file");
    Plan to_game = Compare(image, kType, game_image, kType), to_server = Compare(own, kType, server_image, kType);
    Check(!to_server.missing, what + ": values missing");
    Unite(to_game, to_server);
    Check(to_game.changes.size() == to_server.changes.size(), what + ": the plans do not cover the same");
    const auto on = [&](int side) {
        const Plan& plan = side == 2 ? to_server : to_game;
        Write(image, kType, plan, side != 0);
        if (side == 0) return loaded == mod;
        return !Compare(image, kType, side == 1 ? game_image : server_image, kType);
    };
    for (const int side : {1, 2, 0, 2, 1, 0, 1, 1, 2, 2, 0, 0}) Check(on(side), what + ": wrong side " + std::to_string(side));
}

void CheckServerSide() {
    const Bytes a = MakeWhole(1), b = MakeWhole(2), c = MakeWhole(3);
    CheckThreeSides("three files", a, b, c);
    CheckThreeSides("the file is the server's", a, b, b);
    CheckThreeSides("the file is the game's", a, b, a);
    CheckThreeSides("the server's is the game's", a, a, c);
    // One value only the game has, one only the server has.
    Bytes game = c, server = c;
    const uint32_t engine = Load(c.data() + Load(c.data() + 104, 4) - kType + 144, 4) - kType;
    Store(game.data() + engine + 4, 4, 1);
    Store(server.data() + engine + 16, 4, 2);
    CheckThreeSides("a value each", game, server, c);

    Filled raw, natural;
    for (int sim = 0; sim < 2; ++sim)
        for (int i = 0; i < 6; ++i) natural.words[sim][i] = std::bit_cast<uint32_t>(1.0f + i);
    raw.words[0][1] = std::bit_cast<uint32_t>(4.0f);
    raw.words[1][4] = std::bit_cast<uint32_t>(9.0f);
    const Filled full = FillIn(raw, natural, 0.5f);
    Check(AsFloat(full.words[0][0]) == 1.0f && AsFloat(full.words[0][1]) == 4.0f && AsFloat(full.words[0][2]) == 3.0f,
          "a size that is zero comes from the model");
    Check(AsFloat(full.words[0][3]) == 0.5f && AsFloat(full.words[0][4]) == 2.0f, "the inertia comes from the size");
    Check(full.words[1][3] == 0 && AsFloat(full.words[1][4]) == 9.0f, "an inertia of the file stays");
}

// Files made to keep a value of the mod's, or to have one of the game's in the wrong place, once the game's are written.
void CheckForged() {
    const Bytes good = MakeWhole(1);
    const auto sound = [](Bytes file) { return Sound(FileImage{file}, kType); };
    Check(sound(good), "a whole file is refused");
    const auto word = [&](uint32_t at) { return Load(good.data() + at, 4); };
    const uint32_t base = word(104) - kType, mods = word(108) - kType, table = word(kUpgradeTable) - kType;
    const auto with = [&](uint32_t at, uint32_t value) {
        Bytes file = good;
        Store(file.data() + at, 4, value);
        return file;
    };
    Check(!sound(with(104, word(108))), "base and mods in one place");
    Check(!sound(with(base + 144, word(mods + 144))), "one engine for both");
    Check(!sound(with(base + 144, word(base + 136) + 92)), "an engine inside a wheel");
    Check(!sound(with(base + 144, kType)), "an engine over the start of the file");
    Check(!sound(with(base + 144, word(128) + 400)), "an engine inside the AI's tables");
    Check(!sound(with(base + 144, 0)), "no engine");
    Check(!sound(with(base + 144, kType + 0xFFF8)), "an engine past the end");
    Check(!sound(with(base + 144, 0x4FFFFFF0)), "an engine before the file");
    Check(!sound(with(base + 144, 0xFFFFFFF0)), "a pointer that wraps");
    Check(!sound(with(table + 12, word(table + 20))), "two upgrade lists in one place");
    for (const Upgrades& upgrades : kUpgrades) {
        Bytes fewer = good, wild = good;
        Store(fewer.data() + table + upgrades.slot + 4, 2, upgrades.least - 1);
        Store(wild.data() + table + upgrades.slot + 4, 2, 0xFFFF);
        Check(!sound(fewer), "an upgrade record less");
        Check(!sound(wild), "a wild record count");
    }
    Bytes shorter(good.begin(), good.begin() + 100);
    Check(!sound(shorter), "a file cut short");
    // The copy of such a file stays inside it too.
    Bytes broken = with(base + 144, 0xFFFFFFF0);
    Bytes copy = CopyPhysics(FileImage{broken}, kType);
    Check(Compare(FileImage{copy}, kType, FileImage{broken}, kType).missing != 0, "a missing part is not missing in the copy");
}

void CheckSamples() {
    std::map<std::string, Samples> cars;
    ReadSamples("sample\r\n{\r\n\tname VP_One\r\n\tmod 0\r\n\tperformance 0.31\r\n\tspeed 0.24\r\n}\r\n"
                "sample\r\n{\r\n\tname vp_one\r\n\tmod 0\r\n\tperformance 0.9\r\n\tspeed 0.9\r\n}\r\n"
                "sample {name vp_one mod 100 performance 0.56 speed 0.50 }\n"
                "sample {name vp_one mod 50 performance 0.45 speed 0.38 }\n"
                "sample {name vp_two mod 0 performance 0.30 speed 0.25 } sample { mod 0 }",
                [&](const std::string& name, const Sample& sample) { cars[name].add(sample); });
    Check(cars.size() == 2, "sample names");
    Check(cars["vp_one"].complete(), "samples of a car");
    Check(!cars["vp_two"].complete(), "a car with one sample is complete");
    const Sample* first = cars["vp_one"].find(0);
    Check(first && first->performance == 0.31f && first->speed == 0.24f, "the first entry of a level is not kept");
    Check(RatingDistance(cars["vp_one"], cars["vp_one"]) == 0.0f, "distance to itself");
    Check(RatingDistance(cars["vp_one"], cars["vp_two"]) > 0.0f, "distance to another");
    const Samples slow{{{0, 0.2f, 0.2f}, {50, 0.3f, 0.3f}, {100, 0.4f, 0.4f}}};
    Check(RatingDistance(Samples{}, slow) < RatingDistance(Samples{}, cars["vp_one"]),
          "a car without a rating is not closest to the slowest");
    const Samples odd{{{25, 0.9f, 0.9f}, {0, std::nanf(""), 0.0f}}};
    Check(RatingDistance(odd, slow) == RatingDistance(Samples{}, slow), "levels the game does not have count");
}

// Every file against itself, and into and out of every eighth other one.
int CheckFolder(const std::filesystem::path& folder) {
    std::map<std::string, Bytes> files;
    for (const auto& car : std::filesystem::directory_iterator(folder)) {
        const std::string name = car.path().filename().string();
        std::ifstream in(car.path() / (name + ".xct"), std::ios::binary);
        if (in) files[name] = Bytes(std::istreambuf_iterator<char>(in), {});
    }
    int swaps = 0;
    for (auto& [stock, stock_file] : files) {
        int turn = static_cast<int>(stock.size());
        for (auto& [mod, mod_file] : files) {
            if (stock != mod && ++turn % 8) continue;
            CheckSwap(mod + " in " + stock, stock_file, mod_file);
            ++swaps;
        }
    }
    std::printf("%zu file(s), %d swap(s)\n", files.size(), swaps);
    for (auto it = files.begin(); it != files.end(); ++it) {
        Check(Sound(FileImage{it->second}, kType), it->first + ": refused");
        const auto next = std::next(it) == files.end() ? files.begin() : std::next(it);
        const auto after = std::next(next) == files.end() ? files.begin() : std::next(next);
        CheckThreeSides(it->first, next->second, after->second, it->second);
    }
    if (files.contains("vp_vw_golf_83") && files.contains("vp_aud_r8_08")) {
        Bytes stock = files["vp_vw_golf_83"], loaded = files["vp_aud_r8_08"];
        const FileImage image{loaded}, stock_image{stock};
        const Plan plan = Compare(image, kType, stock_image, kType);
        std::printf("R8 in the Golf: %zu values; %.0f hp, top gear %.0f mph", plan.changes.size(),
                    ReadFloat(image, kType, kPowerAt), ReadFloat(image, kType, kTopGearAt));
        Write(image, kType, plan, true);
        std::printf(" -> %.0f hp, %.0f mph\n", ReadFloat(image, kType, kPowerAt), ReadFloat(image, kType, kTopGearAt));
    }
    return static_cast<int>(files.size());
}

}  // namespace

int main(int argc, char** argv) {
    CheckMadeUp();
    CheckServerSide();
    CheckForged();
    CheckSamples();
    if (argc > 1) Check(CheckFolder(argv[1]) > 0, "no physics file in the folder");
    std::printf("%d check(s), %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
