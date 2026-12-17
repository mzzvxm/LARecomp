// Makes a resource the game can map in full, or says why it cannot.
//
// The game cuts each segment of a resource into chunks and maps only what its
// chunk table covers (rsc5_placement.h). A mod's resource whose flag describes a
// segment the table covers short has a tail no pointer can land in without
// stopping the game in its fixup. Nothing in the file says so: it is only the
// size in the flag.
//
// The repair is padding. A segment is grown with zeros at its own end to the
// smallest size, at or above the declared one, that the game maps in full, and
// both segments' chunks have to fit the table together: when they do not, a
// segment is written in a coarser page class (the same bytes in bigger chunks,
// so fewer of them). No
// virtual address moves (a virtual pointer counts from the start of the virtual
// segment, a physical one from the start of the physical segment, and the zeros go
// after the last byte of each), so every pointer in the resource still lands
// where it did.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "rpf3.h"
#include "rsc5.h"

namespace mc::modloader {

// What the game would do short of `flag`, for the log: "the virtual segment holds
// 31744 bytes and the game maps 28672", and, when the chunks of both segments
// together pass the game's table, how many it takes. Empty for a flag it places.
std::string DescribePlacement(uint32_t flag);

// Grows each segment of `resource` that the game maps short to the next size it
// maps in full: zeros at the end of the virtual segment (before the physical one)
// and at the end of the physical one, and the flag and sizes updated to match.
// False, with the reason in `error`, when a segment has no encoding that does.
bool PadToPlaceable(Rsc5Resource& resource, std::string& error);

enum class PlacementRepair {
    kUnchanged,  // not a resource, or the game maps both segments in full already
    kRepaired,   // `file` and `flag` now describe a resource it does
    kRefused,    // it could not be repaired; `error` says why and `file`, `flag` are untouched
};

// `file` is a resource as an archive entry holds it and `flag` the entry's flag
// word, bit 31 set: bit 30 set means an RSC5 header and an LZX stream, bit 30
// clear a 12-byte header and the segments. A resource the game maps short is
// inflated if it is compressed, padded (PadToPlaceable) and packed again through
// BuildRsc5File, which picks the shape the game reads (so the packed file can be
// uncompressed where the original was not).
PlacementRepair RepairResourcePlacement(std::vector<uint8_t>& file, uint32_t& flag,
                                        uint32_t resource_type, std::string& error);

// What the mod loader does with a resource on its way into the archive, decided
// here so a host test reaches every branch; the loader only logs and reports it.
enum class PlacementVerdict {
    kFine,        // the game places it as it is, or repair is switched off: untouched
    kRepaired,    // padded; `file` and `flag` (or the resource) are the repaired ones
    kLeftOut,     // it could not be padded and load_refused is off: the file stays as it was and is not added
    kLetThrough,  // it could not be padded and load_refused is on: it goes in as it is
};

struct PlacementOutcome {
    PlacementVerdict verdict = PlacementVerdict::kFine;
    uint32_t old_flag = 0;
    std::string problem;  // DescribePlacement(old_flag); empty when fine
    std::string reason;   // why it could not be padded (kLeftOut, kLetThrough)
};

// A resource in an archive entry's shape (RepairResourcePlacement). `repair` is
// model_mods_repair_placement and `load_refused` model_mods_load_refused.
PlacementOutcome VetPlacement(std::vector<uint8_t>& file, uint32_t& flag, uint32_t resource_type,
                              bool repair, bool load_refused);

// The same for bare segments (a mod's uncompressed file behind its header): the
// resource is padded in place.
PlacementOutcome VetBareResource(Rsc5Resource& resource, bool repair, bool load_refused);

// Told about each resource the gate vetted and found wrong, with the entry's path
// and the flag it carries now.
using PlacementReport =
    std::function<void(const PlacementOutcome& outcome, const std::string& path, uint32_t flag)>;

// The writer's resource gate (Rpf3Writer::SetResourceGate): every resource on its
// way into an archive goes through VetPlacement, `report` hears about those that
// were not fine, and one that could not be padded is left out unless
// `load_refused`.
Rpf3ResourceGate MakePlacementGate(bool repair, bool load_refused, PlacementReport report);

}  // namespace mc::modloader
