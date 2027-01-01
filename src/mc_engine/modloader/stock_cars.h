// The physics file and the class rating a car has without mods, for the online rules (online/stock_physics.cpp).
//
// The game's own archive answers for a car of the game, whatever the mods put over it, and an installed content package for
// a car that came with one. A car only a mod brings has no file of the game's; it answers with another car's:
//   - built out of a donor (parts.txt): the donor;
//   - shipped whole: the car of the game that rates closest to what the mod says of its car, the slowest one when it says
//     nothing, and a motorcycle for a motorcycle.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "../online/stock_physics_rules.h"

namespace mc::modloader {

struct StockTune {
    std::string car;            // the car the file is of
    std::vector<uint8_t> data;  // unpacked, as stock_physics::FileImage reads it
};

// The loader built `car` out of `donor`.
void NoteCarDonor(std::string_view car, std::string_view donor);

// The file the game, or an installed content package, ships under that name, unpacked. It may be the one every car without
// physics of its own has (traffic), which FindStockTune does not take for an answer.
bool ReadShippedTune(std::string_view car, std::vector<uint8_t>& out);

// `rating` and `motorcycle` are the mod's word on a car that has neither a file of the game's nor a donor. False when the
// archives cannot be read. Opens and reads archives: for when a car loads, not for every frame.
bool FindStockTune(std::string_view car, const larecomp::stock_physics::Samples& rating, bool motorcycle, StockTune& out);

// A physics file as a mod ships it (an archive's resource with or without the LARC wrapper, or bare segments behind a 16-byte
// header), unpacked. Any thread.
bool UnpackModTune(std::vector<uint8_t> file, std::vector<uint8_t>& out, std::string& error);
bool ReadModTune(const std::filesystem::path& path, std::vector<uint8_t>& out);

// False for a car the game does not rate and whose donor, if it has one, is not rated either.
bool FindStockSamples(std::string_view car, larecomp::stock_physics::Samples& out);

}  // namespace mc::modloader
