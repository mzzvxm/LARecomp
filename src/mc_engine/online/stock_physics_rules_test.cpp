// Check of stock_physics_rules.h, no game needed. Two made up physics files go through the comparison and back; with a
// folder of the player's own unpacked files as the argument (<folder>/<car>/<car>.xct), every one of those does too.
#include "car_state_rules.h"
#include "physics_watch.h"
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

// Every value on its own: changed behind the copy's back, found, named and put back, with nothing else touched.
void CheckWatch() {
    const Bytes original = MakeFile(3);
    Bytes file = original;
    const FileImage image{file};
    Snapshot kept;
    const auto nothing = [](const char*, const Place&, uint32_t, uint32_t) {};
    Check(!kept && kept.RestoreFile(image, kType, true, nothing) == 0, "an empty copy finds something");
    kept.TakeFile(image, kType);
    Check(kept.RestoreFile(image, kType, true, nothing) == 0, "an untouched file differs");

    UpgradeCounts counts;
    counts.fill(2);
    int values = 0, missed = 0;
    std::vector<Place> places;
    ForEachFileValue(counts, [&](const Place& place, const char*) { places.push_back(place); });
    for (const Place& place : places) {
        // A count that grows would only be put back; the copy never follows it.
        uint8_t* at = Follow(image, kType, place);
        at[place.size - 1] ^= 1;  // the smallest step there is
        bool right = false;
        const uint32_t found = kept.RestoreFile(image, kType, true, [&](const char*, const Place& where, uint32_t, uint32_t) {
            right = where == place;
        });
        ++values;
        missed += found != 1 || !right || file != original;
    }
    Check(values > 4000 && missed == 0, "file values that are not put back: " + std::to_string(missed));

    file[file.size() - 1] ^= 1;  // no physics there
    Check(kept.RestoreFile(image, kType, true, nothing) == 0, "something that is no physics value is watched");
    file = original;
    Follow(image, kType, kPowerAt)[0] ^= 1;
    const Bytes changed = file;
    Check(kept.RestoreFile(image, kType, false, nothing) == 1 && file == changed, "looking only writes");

    // The live car has its objects at other slots.
    Bytes car(0x8000);
    uint32_t next = 0x400;
    const auto point = [&](uint32_t from) {
        Store(car.data() + from, 4, kType + next);
        next += 0x180;
        return next - 0x180;
    };
    point(kLiveInput);
    point(kLiveGyro);
    const uint32_t sim = point(kLiveSim);
    for (const Part& part : kSimParts) point(sim + part.slot);
    const Bytes clean = car;
    const FileImage live{car};
    Snapshot driven;
    driven.TakeLive(live, kType);
    places.clear();
    ForEachLiveValue([&](const Place& place, const char*) { places.push_back(place); });
    missed = 0;
    for (const Place& place : places) {
        Follow(live, kType, place)[place.size - 1] ^= 1;
        missed += driven.RestoreLive(live, kType, true, nothing) != 1 || car != clean;
    }
    Check(places.size() > 200 && missed == 0, "live values that are not put back: " + std::to_string(missed));
    for (const Place& place : {Place{kLiveSim, 0, 112, 4}, Place{kLiveSim, 136, 40, 4}, Place{kLiveSim, 140, 80, 4}}) {
        Follow(live, kType, place)[0] ^= 1;
        Check(driven.RestoreLive(live, kType, true, nothing) == 0, "a value the game moves is watched");
    }
    car = clean;
    Store(Follow(live, kType, kLiveIdleRpm), 4, 0x447A0000);
    Store(Follow(live, kType, kLiveEngageRpm), 4, 0x45A28000);
    driven.TakeLive(live, kType);
    Store(Follow(live, kType, kLiveEngageRpm), 4, 0x447A0000);
    Check(driven.RestoreLive(live, kType, true, nothing) == 0, "the clutch of a car the game drives is put back");
    Store(Follow(live, kType, kLiveEngageRpm), 4, 0x447A0001);
    Check(driven.RestoreLive(live, kType, true, nothing) == 1 && Load(Follow(live, kType, kLiveEngageRpm), 4) == 0x45A28000,
          "any other clutch value is left");
    std::printf("watch: %d file value(s), %zu live value(s)\n", values, places.size());
}

void CheckNitro() {
    NitroWatch watch;
    Check(watch.object() == 0, "a nitro watch begins with something");
    const Nitro full{4, 4, 0.0f, false};
    watch.Begin(1, {99, 4, 0.0f, false}, 4);
    Check(watch.Settle({99, 4, 0.0f, false}, 4) == full, "more than the car gets is kept at the beginning");
    Check(watch.Settle({99, 99, 0.0f, false}, 4) == full, "a raised count or refill is kept");

    const Nitro used{3, 4, 1.0f, true};
    watch.Given(used);
    Check(watch.Settle({4, 4, 1.0f, true}, 4) == used, "a frozen count is kept");
    const Nitro half{3, 4, 0.5f, true};
    Check(watch.Settle(half, 4) == half, "the running nitro does not go on");
    Check(watch.Settle(used, 4) == half, "a frozen boost is kept");
    Check(watch.Settle({3, 4, std::nanf(""), true}, 4) == half, "a boost that is no number is kept");
    const Nitro over{3, 4, 0.0f, false};
    Check(watch.Settle(over, 4) == over, "the running nitro does not end");
    Check(watch.Settle({3, 4, 1.0f, true}, 4) == over, "a nitro nobody used runs");

    watch.Given({6, 4, 0.0f, false});
    Check(watch.Settle({6, 4, 0.0f, false}, 4).count == 6, "a pickup above the start is taken away");
    Check(watch.Settle({2, 4, 0.0f, false}, 4).count == 2, "the game cannot take nitro away");
    Check(watch.Settle({4, 4, 0.0f, false}, 4).count == 2, "what was taken away comes back");
}

void CheckCarState() {
    using namespace larecomp::car_state;
    DamageWatch damage;
    damage.Given({30.0f, 30.0f});
    Check(damage.Settle({0.0f, 30.0f}) == Damage{30.0f, 30.0f}, "damage set to zero is not put back");
    Check(damage.Settle({0.0f, 0.0f}) == Damage{30.0f, 30.0f}, "damage set to zero in both is not put back");
    Check(damage.Settle({std::nanf(""), 30.0f}) == Damage{30.0f, 30.0f}, "damage that is no number stays");
    Check(damage.Settle({45.0f, 50.0f}) == Damage{45.0f, 50.0f}, "more damage is taken away");
    damage.Given({0.0f, 0.0f});
    Check(damage.Settle({0.0f, 0.0f}) == Damage{}, "a repair is undone");

    ChargeWatch charges;
    charges.Given(2);
    Check(charges.Settle(1) == 1, "a used charge comes back");
    Check(charges.Settle(9) == 1, "charges out of nowhere stay");
    charges.Given(2);
    Check(charges.Settle(2) == 2, "a charge the game gave is lost");
    Check(charges.Settle(0) == 0 && charges.Settle(1) == 0, "a charge after the last one stays");

    MotionWatch motion;
    const Motion still{}, moving{1, 2, 3, 4, 5, 6};
    motion.Given(moving);
    Check(motion.Same(moving) && !motion.Same(still) && motion.kept() == moving, "motion is not kept");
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
    CheckWatch();
    CheckNitro();
    CheckCarState();
    CheckSamples();
    if (argc > 1) Check(CheckFolder(argv[1]) > 0, "no physics file in the folder");
    std::printf("%d check(s), %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
