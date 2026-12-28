// Gives back the memory a wheel asks for and does not use.
//
// The game takes a resource's whole declared size out of the streaming heap, which the city shares. A wheel grown by a
// tool declares several times what it draws from: each buffer has to sit inside one of the blocks the resource is cut
// into (rsc5_placement.h), so it was pushed to the next 1 or 2 MiB block, and the donor's own buffers stayed behind.
// Here the buffers are put close together and the segment is written in the smallest size that still keeps each one
// inside a block. Nothing a buffer holds changes, only where it is.
//
// Only a drawable with its buffers in the physical segment, which is a wheel. A body or a part keeps them in the virtual
// one, among its structures, and stays as it is.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "rsc5.h"

namespace mc::modloader {

struct Rsc5Compaction {
    bool changed = false;
    uint32_t before = 0, after = 0;  // bytes of the physical segment
    std::string reason;              // why it could not be done; empty when there was nothing to do or to gain
};

// `resource` stays as it is unless every pointer to a buffer is one the format is known to have.
Rsc5Compaction CompactPhysicalBuffers(Rsc5Resource& resource);

// The same for a file as an archive entry holds it, with its flag word. A compressed one is left alone: it is 32 KiB at
// most.
Rsc5Compaction CompactResourceFile(std::vector<uint8_t>& file, uint32_t& flag, uint32_t resource_type);

}  // namespace mc::modloader
