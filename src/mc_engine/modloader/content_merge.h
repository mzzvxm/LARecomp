// Merging one game file that a downloaded content archive and a mod both ship.
//
// The game mounts the content archives after the list sub_822C4630 builds, so a
// file in both is the content's. The mod archive is moved behind them (see
// PromoteModArchives), which makes the mod's copy win -- and so that copy has
// to carry what the content added. These are the merges for the files that can
// be put together: string tables and the performance sample lists. No game or
// SDK dependency, so content_merge_test.cpp runs on its own.
#pragma once

#include <cstdint>
#include <string>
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

// Union of two "sample { name X mod N ... }" lists: a sample of `over` replaces
// the one of `under` with the same name and mod.
bool MergeSampleList(const Bytes& under, const Bytes& over, Bytes& out, std::string& error);

// A wheel list (tune/vehicle/wheel_models[000N].list) that lost its path to
// another mod's. The game reads eight of them in order and numbers rims and
// tire brands as they come, so what `extra` adds goes to the end of `tail`, the
// last list: nothing already in the catalog moves. `catalog` is the lists the
// game will read; a rim, brake, tire or tire brand that they or `tail` already
// name is not added again. `added` counts the new names. `tail` may start empty.
bool AppendWheelEntries(const std::vector<Bytes>& catalog, const Bytes& extra, Bytes& tail,
                        size_t& added, std::string& error);

enum class Kind { kNone, kStringTable, kSampleList };

// What can merge the file at this archive path.
Kind KindOf(const std::string& archive_path);

}  // namespace mc::modloader::merge
