// Merging one game file that a downloaded content archive and a mod both ship.
//
// The game mounts the content archives after the list sub_822C4630 builds, so a
// file in both is the content's. The mod archive is moved behind them (see
// PromoteModArchives), which makes the mod's copy win -- and so that copy has
// to carry what the content added. These are the merges for the files that can
// be put together: string tables, the performance sample lists and the vehicle
// lists. No game or
// SDK dependency, so content_merge_test.cpp runs on its own.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace mc::modloader::merge {

using Bytes = std::vector<uint8_t>;

// Three-way merge of .strtbl files, per language and key. `over` wins where it
// differs from `stock`; where it only repeats the shipped text, `under` keeps
// its own. A null `stock` means the game ships no such table, so `over` wins on
// every key it has. Keys of both are kept. False, with `error`, when a table
// does not parse.
bool MergeStringTable(const Bytes* stock, const Bytes& under, const Bytes& over, Bytes& out,
                      std::string& error);

// Copies the English block over an empty Portuguese one (language 5 over
// language 0). True when `out` holds the changed table. False when there is
// nothing to fill, with `error` empty, or when the table does not parse.
bool FillEmptyPortuguese(const Bytes& in, Bytes& out, std::string& error);

// The key hashes a .strtbl has English text for (language 0). False, with
// `error`, when the table does not parse.
bool StringKeys(const Bytes& table, std::set<uint32_t>& hashes, std::string& error);

// The hash a table stores a key under: the game's, of the lowercased key.
uint32_t StringKeyHash(const std::string& key);

// The English text of a key, empty when the table has none.
std::u16string StringText(const Bytes& table, const std::string& key);

// A .strtbl of its own with these keys, the same text in every language.
Bytes BuildStringTable(const std::vector<std::pair<std::string, std::u16string>>& texts);

// Union of two "sample { name X mod N ... }" lists: a sample of `over` replaces
// the one of `under` with the same name and mod.
bool MergeSampleList(const Bytes& under, const Bytes& over, Bytes& out, std::string& error);

inline constexpr size_t kMaxVehicleListBytes = 1024 * 1024;

// Union of two vehicle lists (tune/vehicle/vehicle[000N].lst), blocks of
// "Manufacturer { ... }" and "Vehicle { ... }". A block of `over` replaces the
// one of `under` with the same name, except where it only repeats the one of
// `stock`; a null `stock` means the game ships no such list. The manufacturers
// go first: sub_823971D0 reads them up to the first vehicle and no further.
bool MergeVehicleList(const Bytes* stock, const Bytes& under, const Bytes& over, Bytes& out,
                      std::string& error);

// The vehicles a list names, lowercased, in order. False, with `error`, when
// the list does not parse.
bool VehicleNames(const Bytes& list, std::vector<std::string>& names, std::string& error);

// `in` without the vehicles in `names` (lowercased). The game does not check for
// repeats: a car in two of its lists is in the showroom twice.
bool RemoveVehicles(const Bytes& in, const std::set<std::string>& names, Bytes& out,
                    std::string& error);

// `in` without the vehicles `has_model` refuses; it is asked with the name
// lowercased. `removed` gets their names, in order. `out` is empty when no block
// is left, a manufacturer included.
bool KeepVehicles(const Bytes& in, const std::function<bool(const std::string&)>& has_model,
                  Bytes& out, std::vector<std::string>& removed, std::string& error);

// `in` without the blocks the game's reader cannot read, which would stop the start. `left_out` gets their
// names; `out` is `in` itself when there are none.
bool LeaveOutMisfits(const Bytes& in, Bytes& out, std::vector<std::string>& left_out, std::string& error);

// The number in vehicle<NNNN>.lst, 0 for vehicle.lst, -1 for any other path.
// The game reads 0 to 8.
int VehicleListNumber(const std::string& archive_path);
inline constexpr int kLastVehicleList = 8;

using VehicleLists = std::array<Bytes, kLastVehicleList + 1>;
struct VehicleInput {
    int number;
    Bytes data;
    std::string warning;
    bool passthrough = false;
};

// Inputs are in mod priority order. Empty outputs leave the game file in place.
// An unreadable lone replacement of a readable number stays with the raw loader.
bool BuildVehicleLists(const VehicleLists& game, std::vector<VehicleInput>& mods,
                       VehicleLists& out, const std::function<bool(const std::string&)>& installed,
                       bool reserve_gtr, std::string& error);

// A wheel list (tune/vehicle/wheel_models[000N].list) that lost its path to
// another mod's. The game reads eight of them in order and numbers rims and
// tire brands as they come, so what `extra` adds goes to the end of `tail`, the
// last list: nothing already in the catalog moves. `catalog` is the lists the
// game will read; a rim, brake, tire or tire brand that they or `tail` already
// name is not added again. `added` counts the new names. `tail` may start empty.
bool AppendWheelEntries(const std::vector<Bytes>& catalog, const Bytes& extra, Bytes& tail,
                        size_t& added, std::string& error);

// The names in the top-level "rims" block of a wheel list, in order. A name
// followed by braces of its own is a group, not a rim.
std::vector<std::string> RimNames(const Bytes& list);

// `in` with the names of its "rims" block replaced by `rims`, one per line;
// every other byte stays. False when the list has no closed rims block.
bool ReplaceRims(const Bytes& in, const std::vector<std::string>& rims, Bytes& out,
                 std::string& error);

// A car stores its rim as a position in the catalog, and the game numbers the
// rims as the lists come, each name once (sub_8239A128 skips a name it already
// has). Keeping a previous run's order keeps every saved car's rim:
//   remembered  the previous order, then every installed name it lacks, in the
//               order installed; what to remember for the next run
//   catalog     remembered, cut after its last installed name
//   absent      the names in catalog that no installed list has any more
// `installed` is the catalog the game would build this run. Names compare
// exactly, as the game compares them.
struct RimOrder {
    std::vector<std::string> remembered;
    std::vector<std::string> catalog;
    std::vector<std::string> absent;
};
RimOrder KeepRimOrder(const std::vector<std::string>& remembered,
                      const std::vector<std::string>& installed);

// A car config a mod ships names its rim by position, counted in the catalog
// its author had: the game's lists with the mod's own in their places. Kept
// order (KeepRimOrder) and lists two mods share (AppendWheelEntries) move rims
// in the catalog the player gets, and the same number then names another
// mod's wheel. Returns where the rim at `index` of `native` is in `catalog`,
// or kRimByName when `index` is past the end of `native` (the game's "the
// car's own rim") or its name is in no installed list any more.
constexpr uint32_t kRimByName = 0xFFFFFFFFu;
uint32_t MoveRimIndex(const std::vector<std::string>& native,
                      const std::vector<std::string>& catalog, uint32_t index);

// The game's list of the texture dictionaries it may stream (resources/ui/
// textures/streamables.xlist, one "folder\name " per line between "{" and
// "}"): sub_82213398 reads it at boot and looks a picture up by name in what it
// found, so a garage picture that is not listed is never loaded, whatever the
// archive holds. `names` are in that form ("garage\dyntextures\showroom\sh_x");
// the ones `base` already lists are not added twice. `added` counts the new
// lines. False, with `error`, when the list has no closing brace.
bool AddStreamableNames(const Bytes& base, const std::vector<std::string>& names, Bytes& out,
                        size_t& added, std::string& error);

// The names a streamables list holds, as written, between its "{" and its "}".
std::vector<std::string> StreamableNames(const Bytes& list);

// The mods' own copies of that list made into one: the first copy that can be added to, with the names of the other
// copies and then `more` added. `used` is that copy's index. False, with `error`, when no copy can be added to.
bool CombineStreamables(const std::vector<Bytes>& lists, const std::vector<std::string>& more, Bytes& out,
                        size_t& used, size_t& added, std::string& error);

enum class Kind { kNone, kStringTable, kSampleList, kVehicleList };

// What can merge the file at this archive path.
Kind KindOf(const std::string& archive_path);

// The merge for `kind`, `over` laid on `under`.
bool Merge(Kind kind, const Bytes* stock, const Bytes& under, const Bytes& over, Bytes& out,
           std::string& error);

}  // namespace mc::modloader::merge
