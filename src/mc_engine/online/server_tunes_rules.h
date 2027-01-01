// Which files of a server's mods say how its cars drive, and what is taken from them. No game code in here:
// server_tunes_test.cpp runs it.
#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "../modloader/modsbrowser/mod_download.h"
#include "../modloader/modsbrowser/mod_path_rules.h"
#include "server_tunes.h"

namespace larecomp::server_tunes {

inline constexpr uint64_t kMaxFileBytes = 512u << 10;    // a physics file is 32 KB unpacked
inline constexpr uint64_t kMaxTotalBytes = 16u << 20;
inline constexpr int kMaxFiles = 512;

inline std::string TunePath(const std::string& car) { return "resources/vehicle/" + car + "/" + car + ".xct"; }

// The car of files/resources/vehicle/<car>/<car>.xct, lower case; empty for any other path.
inline std::string CarOfTune(std::string_view path) {
    const std::string low = browser::FoldAscii(path);
    constexpr std::string_view kFolder = "files/resources/vehicle/";
    if (!low.starts_with(kFolder)) return {};
    const std::string rest = low.substr(kFolder.size());
    const std::string car = rest.substr(0, rest.find('/'));
    return !car.empty() && car.size() < 32 && low == "files/" + TunePath(car) ? car : std::string();
}

inline bool IsSampleList(std::string_view path) {
    const std::string low = browser::FoldAscii(path);
    return low.starts_with("files/tune/vehicle/car_performance_sample") && low.ends_with(".lst");
}

// What one look at a server may bring into memory.
class Budget {
public:
    bool Take(std::string_view path, uint64_t bytes) {
        if (CarOfTune(path).empty() && !IsSampleList(path)) return false;
        if (bytes == 0 || bytes > kMaxFileBytes || bytes > kMaxTotalBytes - used_ || files_ >= kMaxFiles) return false;
        used_ += bytes;
        ++files_;
        return true;
    }

private:
    uint64_t used_ = 0;
    int files_ = 0;
};

// The class rating the mod's own lists give the car. Left empty unless it has all three levels with real numbers.
inline stock_physics::Samples RatingOf(const std::string& car, const std::string& mod,
                                       const std::vector<browser::ServerFile>& files) {
    stock_physics::Samples rating;
    for (const browser::ServerFile& file : files) {
        if (file.mod != mod || !IsSampleList(file.file.path)) continue;
        stock_physics::ReadSamples(file.data, [&](const std::string& name, const stock_physics::Sample& sample) {
            if (name == car && std::isfinite(sample.performance) && std::isfinite(sample.speed)) rating.add(sample);
        });
    }
    return rating.complete() ? rating : stock_physics::Samples{};
}

// Whether two physics files drive the same.
inline bool SamePhysics(std::vector<uint8_t>& a, std::vector<uint8_t>& b) {
    const stock_physics::FileImage one{a}, other{b};
    const stock_physics::Plan plan = stock_physics::Compare(one, one.root(), other, other.root());
    return !plan && !plan.missing && stock_physics::ReadFilled(one, one.root()) == stock_physics::ReadFilled(other, other.root());
}

inline bool SameTunes(const Tunes& a, const Tunes& b) {
    if (a.size() != b.size()) return false;
    for (const auto& [car, tune] : a) {
        const auto other = b.find(car);
        if (other == b.end() || other->second.mod != tune.mod || other->second.data != tune.data ||
            !(other->second.rating == tune.rating))
            return false;
    }
    return true;
}

}  // namespace larecomp::server_tunes
