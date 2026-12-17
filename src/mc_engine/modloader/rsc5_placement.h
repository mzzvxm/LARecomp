// What the game maps of a resource's segments.
//
// A resource flag word describes two segments. The virtual one takes its page
// count from bits 0..10 and its page shift from bits 11..14; the physical one
// takes them from bits 15..25 and 26..29. A segment is `mantissa * (256 << shift)`
// bytes long. The game does not allocate that as one block: it cuts it into
// chunks and asks for each separately. Which chunks, and how many, comes out of
// the three routines that fill its chunk table:
//
//   count  (virtual sub_821E56D8, physical sub_821E5748)
//     largest = 4096 << shift
//     n       = size / largest, rest = size - n * largest
//     for chunk = largest, largest / 2, ... while chunk > 4096:
//         if rest >= chunk: one more chunk, rest -= chunk
//     one more chunk if anything is left
//   fill   (sub_821E57B8)
//     writes exactly n entries; each takes `chunk` (starting at `largest`),
//     halved, with no floor, until it is no bigger than what is left.
//
// The count puts everything left below 8192 (below 4096 when the shift is 0)
// into ONE chunk, and the fill gives that chunk only the highest set bit of it.
// So a segment is mapped in full when the part of its size below 8192 has at
// most one bit set. Otherwise the table is short, a pointer into the unmapped
// tail has no entry, and the game stops in its fixup ("Invalid fixup, address is
// neither virtual nor physical").
//
// Header only and free of any game or SDK type, so the mod loader and a host
// test can both use it.
#pragma once

#include <cstdint>
#include <vector>

namespace mc::modloader {

// The page count of the largest mantissa and the shifts a flag can carry.
constexpr uint32_t kMaxSegmentMantissa = 0x7FF;
constexpr uint32_t kMaxSegmentShift = 15;

struct SegmentPlacement {
    uint32_t mantissa = 0;
    uint32_t shift = 0;
    uint64_t declared = 0;         // bytes the flag declares
    uint64_t mapped = 0;           // bytes the game's chunk table covers
    std::vector<uint32_t> chunks;  // chunk sizes, in table order

    bool complete() const { return mapped == declared; }
    uint64_t missing() const { return declared - mapped; }
};

inline uint64_t SegmentBytes(uint32_t mantissa, uint32_t shift) {
    return static_cast<uint64_t>(mantissa & kMaxSegmentMantissa) << ((shift & 0xFu) + 8);
}

// The chunks the game builds for a segment of `mantissa` pages of `256 << shift` bytes.
inline SegmentPlacement PlaceSegment(uint32_t mantissa, uint32_t shift) {
    SegmentPlacement out;
    out.mantissa = mantissa & kMaxSegmentMantissa;
    out.shift = shift & 0xFu;
    out.declared = SegmentBytes(out.mantissa, out.shift);

    const uint64_t largest = uint64_t(4096) << out.shift;
    uint64_t count = out.declared / largest;
    uint64_t rest = out.declared - count * largest;
    for (uint64_t chunk = largest; chunk > 4096; chunk >>= 1) {
        if (rest >= chunk) {
            ++count;
            rest -= chunk;
        }
    }
    if (rest != 0) ++count;

    uint64_t chunk = largest;
    uint64_t remaining = out.declared;
    for (uint64_t i = 0; i < count; ++i) {
        if (remaining < chunk) {
            do {
                chunk >>= 1;
            } while (remaining < chunk);
        }
        out.chunks.push_back(static_cast<uint32_t>(chunk));
        out.mapped += chunk;
        remaining -= chunk;
    }
    return out;
}

inline SegmentPlacement PlaceVirtualSegment(uint32_t flag) {
    return PlaceSegment(flag & 0x7FFu, (flag >> 11) & 0xFu);
}

inline SegmentPlacement PlacePhysicalSegment(uint32_t flag) {
    return PlaceSegment((flag >> 15) & 0x7FFu, (flag >> 26) & 0xFu);
}

// True when the game maps both segments of `flag` in full.
inline bool FlagPlaceable(uint32_t flag) {
    return PlaceVirtualSegment(flag).complete() && PlacePhysicalSegment(flag).complete();
}

// The smallest page count of at least `bytes` bytes (at `shift`) that the game
// maps in full. False when no count up to 0x7FF does. Padding a segment to that
// size is what makes it placeable: nothing in it moves.
inline bool SmallestPlaceableMantissa(uint64_t bytes, uint32_t shift, uint32_t& mantissa) {
    if (shift > kMaxSegmentShift) return false;
    const uint64_t unit = uint64_t(256) << shift;
    // A count that places is never more than a few steps away: every multiple
    // of 8192 does.
    for (uint64_t count = (bytes + unit - 1) / unit; count <= kMaxSegmentMantissa; ++count) {
        if (PlaceSegment(static_cast<uint32_t>(count), shift).complete()) {
            mantissa = static_cast<uint32_t>(count);
            return true;
        }
    }
    return false;
}

// The smallest size of at least `bytes` that the game maps in full, in the page
// class `shift` if it can be written there and in the next coarser one that can
// otherwise. False when none can.
inline bool SmallestPlaceableEncoding(uint64_t bytes, uint32_t shift, uint32_t& mantissa,
                                      uint32_t& out_shift) {
    for (uint32_t candidate = shift; candidate <= kMaxSegmentShift; ++candidate) {
        if (SmallestPlaceableMantissa(bytes, candidate, mantissa)) {
            out_shift = candidate;
            return true;
        }
    }
    return false;
}

}  // namespace mc::modloader
