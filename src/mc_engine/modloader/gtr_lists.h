// The two text lists a car has to be in for the game to know it: the roster and
// the performance samples. No game or SDK types, so a host test can run it.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace mc::modloader::gtr {

using Bytes = std::vector<uint8_t>;

inline constexpr const char* kRosterPath = "tune/vehicle/vehicle.lst";

// The game reads performance samples from car_performance_sample_<n>.lst for n
// = 0 to 4 and from nothing else: the loop in sub_8239C6F0 formats
// "car_performance_sample_%d" and the extension "lst" and skips a number that
// has no file. The archive also holds an unnumbered car_performance_sample.lst,
// an older copy of _0 that nothing opens. A car whose name is in no numbered
// list gets "Unable to find a car sample" in the game's log and a rating of 0,
// which is class D, whatever the roster says. The base cars' samples are in _0.
inline constexpr int kSampleListCount = 5;
inline constexpr const char* kSamplesPath = "tune/vehicle/car_performance_sample_0.lst";

// Whether the game opens `path` for samples.
bool IsReadSampleList(std::string_view path);

// Appends `block` to the list `text` unless the list already names `car`
// (without regard to case). False when it did, leaving `text` as it was.
bool AppendEntry(Bytes& text, std::string_view car, std::string_view block);

// Whether a vehicle list has an entry named `car` (without regard to case). An
// entry that only borrows the car, in its PoliceDesc, is not one.
bool ListsVehicle(const Bytes& text, std::string_view car);

// The numbered lists the game reads after the roster, vehicle0001.lst to _0008.
inline constexpr int kExtraRosterCount = 8;

struct ListFile {
    std::string path;
    Bytes data;
};

// Reads the copy of a list the game would read: a mod's, else a content
// package's, else the shipped one.
using ReadList = std::function<bool(const std::string& path, Bytes& out)>;

// The car's roster entry and its samples, each appended to the list the game
// reads them from. A car one of the numbered vehicle lists has is not added to
// the roster: the game would show it twice. `out` gets a file for each list that
// changed. False, with `failed` naming the list, when one cannot be read.
bool AddToLists(const ReadList& current, std::string_view car, std::string_view roster_block,
                std::string_view sample_block, std::vector<ListFile>& out, std::string& failed);

}  // namespace mc::modloader::gtr
