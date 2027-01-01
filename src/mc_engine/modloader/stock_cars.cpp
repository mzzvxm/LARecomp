#include "stock_cars.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <utility>

#include <rex/kernel/title_paths.h>
#include <rex/kernel/title_runtime.h>

#include "dlc_content.h"
#include "gtr_restore.h"
#include "larecomp_log.h"
#include "rpf3.h"
#include "rsc5.h"
#include "settings/immortal.h"

namespace mc::modloader {
namespace {

using larecomp::stock_physics::FileImage;
using larecomp::stock_physics::LowerName;
using larecomp::stock_physics::Sample;
using larecomp::stock_physics::Samples;

constexpr uint32_t kTuneType = 0x50000000u;
constexpr int kSampleLists = 5;

struct Cars {
    std::mutex mutex;
    std::map<std::string, std::string> donors;  // under mutex, as the rest; both names lowercase
    bool opened = false;
    bool open = false;
    Rpf3Reader stock;
    bool rated = false;
    std::map<std::string, Samples> samples;
};
Cars& g_cars = larecomp::Leak<Cars>();

std::string TunePath(const std::string& car) { return "resources/vehicle/" + car + "/" + car + ".xct"; }

bool OpenStock() {
    if (g_cars.opened) return g_cars.open;
    auto* runtime = REX_RUNTIME();
    if (!runtime) return false;
    g_cars.opened = true;
    g_cars.open = g_cars.stock.Open(runtime->GetTitlePaths().game_root.Get() / "xarchive_cache.rpf");
    if (!g_cars.open) LARECOMP_APP_ERROR("[stock-physics] cannot open the game's archive; cars stay as they are");
    return g_cars.open;
}

bool Unpack(const std::string& path, const std::vector<uint8_t>& file, std::vector<uint8_t>& out) {
    Rsc5Resource resource;
    std::string error;
    if (!ReadRsc5File(file, resource, error)) {
        LARECOMP_APP_ERROR("[stock-physics] {}: {}", path, error);
        return false;
    }
    out = std::move(resource.data);
    return true;
}

// The file every car without one of its own ships with: 2000 kg, 500 hp, 100 mph. Traffic and the unfinished GT-R.
bool Placeholder(std::vector<uint8_t>& data) {
    using namespace larecomp::stock_physics;
    const FileImage image{data};
    return ReadFloat(image, kTuneType, kMassAt) == 2000.0f && ReadFloat(image, kTuneType, kPowerAt) == 500.0f &&
           ReadFloat(image, kTuneType, kTopGearAt) == 100.0f;
}

bool ReadArchiveTune(const std::string& car, std::vector<uint8_t>& out) {
    const std::string path = TunePath(car);
    Rpf3Entry entry;
    std::vector<uint8_t> file;
    return g_cars.stock.Find(path, entry) && !entry.is_directory() && g_cars.stock.ReadFile(entry, file) &&
           Unpack(path, file, out);
}

bool ReadPackageTune(const std::string& car, std::vector<uint8_t>& out) {
    const std::string path = TunePath(car);
    std::vector<uint8_t> file;
    return InstalledDlc().ReadResource(path, file) && Unpack(path, file, out);
}

bool ReadStockTune(const std::string& car, std::vector<uint8_t>& out) {
    if (ReadArchiveTune(car, out) && !Placeholder(out)) return true;
    if (gtr::StockTune(g_cars.stock, car, out)) return true;
    return ReadPackageTune(car, out) && !Placeholder(out);
}

const std::map<std::string, Samples>& StockSampleMap() {
    if (g_cars.rated) return g_cars.samples;
    g_cars.rated = true;
    const auto add = [](const std::vector<uint8_t>& text) {
        larecomp::stock_physics::ReadSamples(
            std::string_view(reinterpret_cast<const char*>(text.data()), text.size()),
            [](const std::string& car, const Sample& sample) { g_cars.samples[car].add(sample); });
    };
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < kSampleLists; ++i) {
            char path[64];
            std::snprintf(path, sizeof(path), "tune/vehicle/car_performance_sample_%d.lst", i);
            if (pass) {
                for (const DlcContent::Version& version : InstalledDlc().Versions(path)) add(version.data);
                continue;
            }
            Rpf3Entry entry;
            std::vector<uint8_t> text;
            if (g_cars.stock.Find(path, entry) && g_cars.stock.ReadPlainFile(entry, text)) add(text);
        }
        if (!pass) {
            const std::string_view gtr = gtr::StockSamples();
            add(std::vector<uint8_t>(gtr.begin(), gtr.end()));
        }
    }
    return g_cars.samples;
}

// The car whose numbers `car` runs on: itself, or the end of its line of donors.
std::string DonorOf(std::string car) {
    for (int step = 0; step < 8; ++step) {
        const auto donor = g_cars.donors.find(car);
        if (donor == g_cars.donors.end() || donor->second == car) break;
        car = donor->second;
    }
    return car;
}

}  // namespace

void NoteCarDonor(std::string_view car, std::string_view donor) {
    std::lock_guard<std::mutex> lock(g_cars.mutex);
    g_cars.donors[LowerName(car)] = LowerName(donor);
}

bool ReadShippedTune(std::string_view car, std::vector<uint8_t>& out) {
    std::lock_guard<std::mutex> lock(g_cars.mutex);
    if (!OpenStock()) return false;
    const std::string own = LowerName(car);
    return ReadArchiveTune(own, out) || ReadPackageTune(own, out);
}

bool FindStockTune(std::string_view car, const Samples& rating, bool motorcycle, StockTune& out) {
    std::lock_guard<std::mutex> lock(g_cars.mutex);
    if (!OpenStock()) return false;
    const std::string own = LowerName(car);
    for (const std::string& name : {own, DonorOf(own)}) {
        out.car = name;
        if (ReadStockTune(name, out.data)) return true;
    }

    std::vector<std::pair<float, const std::string*>> close;
    for (const auto& [name, samples] : StockSampleMap())
        if (samples.complete()) close.emplace_back(larecomp::stock_physics::RatingDistance(rating, samples), &name);
    std::sort(close.begin(), close.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : *a.second < *b.second;
    });
    for (const auto& [distance, name] : close) {
        if (!ReadStockTune(*name, out.data)) continue;
        const bool bike = larecomp::stock_physics::ReadFloat(FileImage{out.data}, kTuneType,
                                                            larecomp::stock_physics::kMassAt) <
                          larecomp::stock_physics::kBikeMassBelow;
        if (bike != motorcycle) continue;
        out.car = *name;
        return true;
    }
    return false;
}

bool UnpackModTune(std::vector<uint8_t> file, std::vector<uint8_t>& out, std::string& error) {
    constexpr size_t kHeader = 16;
    constexpr uint32_t kLarc = 0x4C415243u, kRsc5 = 0x05435352u, kCompressed = 0x40000000u;
    constexpr uint64_t kMost = 1u << 20;  // the game's are 32 KB
    const auto word = [&file](size_t at) { return larecomp::stock_physics::Load(file.data() + at, 4); };
    if (file.size() > kHeader && word(0) == kLarc) file.erase(file.begin(), file.begin() + kHeader);
    if (file.size() <= kHeader || word(0) != kRsc5) {
        error = "not a resource file";
        return false;
    }
    const uint32_t flag = word(8);
    const uint64_t memory = uint64_t(flag & 0x7FFu) << (((flag >> 11) & 0xFu) + 8);
    const uint64_t graphics = uint64_t((flag >> 15) & 0x7FFu) << (((flag >> 26) & 0xFu) + 8);
    if (memory == 0 || memory + graphics > kMost) {
        error = "sizes no physics file has";
        return false;
    }
    if (flag & kCompressed) {
        Rsc5Resource resource;
        if (!ReadRsc5File(file, resource, error)) return false;
        out = std::move(resource.data);
    } else if (file.size() == kHeader + memory + graphics) {
        out.assign(file.begin() + kHeader, file.end());
    } else {
        error = "its size is not the one its header gives";
        return false;
    }
    if (out.size() < memory) {
        error = "cut short";
        return false;
    }
    out.resize(static_cast<size_t>(memory));
    return true;
}

bool ReadModTune(const std::filesystem::path& path, std::vector<uint8_t>& out) {
    std::ifstream input(path, std::ios::binary);
    std::string error;
    return input && UnpackModTune({std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()}, out, error);
}

bool FindStockSamples(std::string_view car, Samples& out) {
    std::lock_guard<std::mutex> lock(g_cars.mutex);
    if (!OpenStock()) return false;
    const std::string own = LowerName(car);
    const auto& samples = StockSampleMap();
    for (const std::string& name : {own, DonorOf(own)}) {
        const auto found = samples.find(name);
        if (found == samples.end()) continue;
        out = found->second;
        return true;
    }
    return false;
}

}  // namespace mc::modloader
