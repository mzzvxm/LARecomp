// Makes a resource the game can map in full, or says why it cannot.
//
// The game cuts each segment of a resource into chunks and maps only what its
// chunk table covers (rsc5_placement.h). A mod's resource whose flag describes a
// segment the table covers short has a tail no pointer can land in without
// stopping the game in its fixup. Nothing in the file says so: it is only the
// size in the flag.
//
// The repair is padding. A segment is grown with zeros at its own end to the
// smallest size, at or above the declared one, that the game maps in full. No
// virtual address moves (a virtual pointer counts from the start of the virtual
// segment, a physical one from the start of the physical segment, and the zeros go
// after the last byte of each), so every pointer in the resource still lands
// where it did.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "rsc5.h"

namespace mc::modloader {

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

}  // namespace mc::modloader
