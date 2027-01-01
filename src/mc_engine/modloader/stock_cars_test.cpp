// Which driving file counts as stock for a car (stock_cars.cpp), against a made up archive. No game.
#include <bit>
#include <cstdio>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "dlc_content.h"
#include "gtr_restore.h"
#include "rpf3.h"
#include "rsc5.h"
#include "stock_cars.h"

using namespace larecomp::stock_physics;
using Bytes = std::vector<uint8_t>;

namespace {

constexpr uint32_t kType = 0x50000000u;

std::map<std::string, Bytes, std::less<>> archive;  // driving files, by car
int failures = 0;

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

void Expect(bool ok, const std::string& car, const char* what) {
    if (ok) return;
    ++failures;
    std::printf("%s: %s\n", car.c_str(), what);
}

// How many values a loaded file has that the stock side of `car` has not; -1 without a stock side.
int Differences(const std::string& car, Bytes loaded, std::string& stock_car) {
    mc::modloader::StockTune stock;
    if (!mc::modloader::FindStockTune(car, Samples{}, false, stock)) return -1;
    stock_car = stock.car;
    const FileImage mine{loaded}, theirs{stock.data};
    return static_cast<int>(Compare(mine, mine.root(), theirs, theirs.root()).changes.size());
}

}  // namespace

namespace mc::modloader {
const DlcContent& InstalledDlc() {
    static DlcContent content;
    return content;
}
bool DlcContent::Has(std::string_view) const { return false; }
bool DlcContent::ReadResource(std::string_view, Bytes&) const { return false; }
std::vector<DlcContent::Version> DlcContent::Versions(std::string_view) const { return {}; }
bool gtr::StockTune(const Rpf3Reader&, std::string_view, Bytes&) { return false; }
std::string_view gtr::StockSamples() { return {}; }
bool Rpf3Reader::Open(const std::filesystem::path&) { return true; }
bool Rpf3Reader::Find(std::string_view path, Rpf3Entry& entry) const {
    entry = {};
    if (path.ends_with("sample_0.lst")) return true;
    uint32_t index = 0;
    for (const auto& [car, file] : archive) {
        ++index;
        if (path.ends_with("/" + car + ".xct")) {
            entry.hash = index;
            return true;
        }
    }
    return false;
}
bool Rpf3Reader::ReadFile(const Rpf3Entry& entry, Bytes& out) const {
    out = std::next(archive.begin(), entry.hash - 1)->second;
    return true;
}
bool Rpf3Reader::ReadPlainFile(const Rpf3Entry&, Bytes& out) const {
    std::string text;
    for (int level : {0, 50, 100})
        text += "sample {name base mod " + std::to_string(level) + " performance 0.4 speed 0.5 }\n";
    out.assign(text.begin(), text.end());
    return true;
}
bool ReadRsc5File(const Bytes& bytes, Rsc5Resource& resource, std::string&) {
    resource.data = bytes;
    return true;
}
}  // namespace mc::modloader

int main() {
    archive = {{"base", MakeFile(1)}, {"vp_chv_police_96", MakeFile(3)}, {"vp_dge_challenger_06", MakeFile(4)}};
    // The substitute for a new car has to weigh what a car does.
    Store(Follow(FileImage{archive.at("base")}, kType, kMassAt), 4, std::bit_cast<uint32_t>(1400.f));
    const struct {
        const char *car, *file;
    } borrowed[] = {
        {"vp_se_chv_plc_96", "vp_chv_police_96"},  {"vp_se_chv_chp_96", "vp_chv_police_96"},
        {"vp_se_dge_plc_06", "vp_dge_challenger_06"}, {"vp_se_dge_ubp_06", "vp_dge_challenger_06"},
        {"vp_se_dge_chp_06", "vp_dge_challenger_06"},
    };
    std::string from;
    for (const auto& [car, file] : borrowed) {
        const Bytes shipped = archive.at(file);
        Bytes changed = shipped;
        uint8_t* power = Follow(FileImage{changed}, kType, kPowerAt);
        Store(power, 4, Load(power, 4) + 1);
        Expect(Differences(car, shipped, from) == 0, car, "unchanged, not taken for stock");
        Expect(from == file, car, "stock side is not the file the game loads");
        Expect(Differences(car, changed, from) == 1, car, "one changed value not found");
        Expect(Differences(car, archive.at("base"), from) > 0, car, "another car's file not found");
        // A mod's car built out of it goes by the same file.
        const std::string own = "addition_of_" + std::string(car);
        mc::modloader::NoteCarDonor(own, car);
        Expect(Differences(own, shipped, from) == 0, own, "unchanged donor file taken for a mod");
        Expect(Differences(own, changed, from) == 1, own, "changed donor file not found");
    }
    // A mod's car under a name of its own, with no donor, goes by the closest rated car as before.
    Expect(Differences("new_car", archive.at("base"), from) == 0 && from == "base", "new_car", "not the rated car's file");
    Expect(Differences("new_car", archive.at("vp_chv_police_96"), from) > 0, "new_car", "its own values not found");
    // A file shipped under the police car's own name comes first.
    archive["vp_se_chv_plc_96"] = MakeFile(5);
    Expect(Differences("vp_se_chv_plc_96", archive.at("vp_se_chv_plc_96"), from) == 0 && from == "vp_se_chv_plc_96",
           "vp_se_chv_plc_96", "its own shipped file");
    if (!failures) std::puts("stock cars: PASS");
    return failures;
}
