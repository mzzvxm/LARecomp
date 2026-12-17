// Reads the chunk table the game keeps for a resource it is placing, for the
// log line printed when its fixup stops ("Invalid fixup, address is neither
// virtual nor physical").
//
// The table lives in a streamer slot (1540 bytes: the four bytes of counts and
// room for 128 entries) and is big-endian guest memory:
//
//   +0   u16 virtual chunk count
//   +2   u16 physical chunk count
//   +4   entries of twelve bytes, virtual ones first, then physical:
//          +0 the address the chunk was built for (0x50000000 up for virtual,
//             0x60000000 up for physical)
//          +4 the address it landed at
//          +8 its size
//
// Only the first `virtual + physical` entries belong to this resource; what
// follows is whatever the slot held before. Header only, with no game or SDK
// type, so the log and a host test read the table the same way.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace mc::modloader {

constexpr uint32_t kFixupSlotEntries = 128;

struct FixupTableEntry {
    uint32_t built_for = 0;
    uint32_t landed_at = 0;
    uint32_t size = 0;
    bool is_virtual = true;
    bool holds = false;  // the address that failed lies inside this chunk
};

struct FixupTableReport {
    bool readable = false;  // the bytes held at least the two counts
    uint32_t virtual_count = 0;
    uint32_t physical_count = 0;
    // False when the counts add up to more than the slot holds (`over_slot`, which
    // no resource the loader writes should do: the game does not check it), or the
    // bytes given are shorter than the counts say. Then `entries` is what could be
    // read, never more than the slot's 128.
    bool counts_fit = true;
    bool over_slot = false;
    uint32_t chunk_total = 0;  // virtual + physical, as the table says
    std::vector<FixupTableEntry> entries;
    uint64_t virtual_bytes = 0;   // what the table maps
    uint64_t physical_bytes = 0;
    int holder = -1;              // index of the entry that holds the address, or -1
    // The address belongs to a segment (0x5... or 0x6...) whose mapped range
    // ends before it: how far past that end it is. Zero when an entry holds it
    // or it belongs to neither segment.
    bool in_virtual = false;
    bool in_physical = false;
    uint64_t mapped_end = 0;
    uint64_t past_end = 0;
};

inline uint32_t FixupBe16(const uint8_t* p) {
    return (uint32_t(p[0]) << 8) | uint32_t(p[1]);
}

inline uint32_t FixupBe32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

// `bytes` is the table as it lies in guest memory, `length` how many bytes of
// it were copied (at least 4 + 12 * (virtual + physical) to see every entry);
// `address` is the address the fixup could not place.
inline FixupTableReport DescribeFixupTable(const uint8_t* bytes, size_t length, uint32_t address) {
    FixupTableReport out;
    if (!bytes || length < 4) return out;
    out.readable = true;
    out.virtual_count = FixupBe16(bytes);
    out.physical_count = FixupBe16(bytes + 2);

    const uint64_t total = uint64_t(out.virtual_count) + out.physical_count;
    out.chunk_total = static_cast<uint32_t>(total);
    if (total > kFixupSlotEntries) {
        out.counts_fit = false;
        out.over_slot = true;
    }
    // Past the slot's 128 entries there is nothing of this resource's table to read.
    const uint64_t readable = std::min<uint64_t>(total, kFixupSlotEntries);
    for (uint32_t i = 0; i < readable; ++i) {
        const size_t at = 4 + size_t(i) * 12;
        if (at + 12 > length) {
            out.counts_fit = false;
            break;
        }
        FixupTableEntry entry;
        entry.built_for = FixupBe32(bytes + at);
        entry.landed_at = FixupBe32(bytes + at + 4);
        entry.size = FixupBe32(bytes + at + 8);
        entry.is_virtual = i < out.virtual_count;
        entry.holds = address >= entry.built_for && uint64_t(address) - entry.built_for < entry.size;
        if (entry.holds && out.holder < 0) out.holder = static_cast<int>(i);
        (entry.is_virtual ? out.virtual_bytes : out.physical_bytes) += entry.size;
        out.entries.push_back(entry);
    }

    if (out.holder < 0) {
        const uint32_t kind = address & 0xF0000000u;
        if (kind == 0x50000000u) {
            out.in_virtual = true;
            out.mapped_end = uint64_t(0x50000000u) + out.virtual_bytes;
        } else if (kind == 0x60000000u) {
            out.in_physical = true;
            out.mapped_end = uint64_t(0x60000000u) + out.physical_bytes;
        }
        if ((out.in_virtual || out.in_physical) && address >= out.mapped_end) {
            out.past_end = uint64_t(address) - out.mapped_end;
        }
    }
    return out;
}

// The lines for the log, without any prefix.
inline std::vector<std::string> FormatFixupTable(const FixupTableReport& report, uint32_t address) {
    std::vector<std::string> lines;
    char text[256];
    if (!report.readable) {
        lines.push_back("the segment table could not be read");
        return lines;
    }
    std::snprintf(text, sizeof text,
                  "segment table: %u virtual and %u physical chunk(s); it maps %llu virtual and "
                  "%llu physical bytes",
                  report.virtual_count, report.physical_count,
                  static_cast<unsigned long long>(report.virtual_bytes),
                  static_cast<unsigned long long>(report.physical_bytes));
    lines.push_back(text);
    if (report.over_slot) {
        std::snprintf(text, sizeof text,
                      "the counts add up to %u chunks, more than the %u entries the streamer slot "
                      "holds: the resource's chunks overran the table",
                      report.chunk_total, kFixupSlotEntries);
        lines.push_back(text);
    } else if (!report.counts_fit) {
        std::snprintf(text, sizeof text,
                      "the counts say %u chunks but the bytes copied hold fewer entries",
                      report.chunk_total);
        lines.push_back(text);
    }
    for (size_t i = 0; i < report.entries.size(); ++i) {
        const FixupTableEntry& e = report.entries[i];
        std::snprintf(text, sizeof text,
                      "  entry %3zu: %-8s built for %#010x landed at %#010x size %#010x delta "
                      "%#010x%s",
                      i, e.is_virtual ? "virtual" : "physical", e.built_for, e.landed_at, e.size,
                      e.landed_at - e.built_for, e.holds ? "   <-- holds it" : "");
        lines.push_back(text);
    }
    if (report.holder >= 0) {
        std::snprintf(text, sizeof text, "entry %d holds %#010x", report.holder, address);
    } else if (report.in_virtual || report.in_physical) {
        std::snprintf(text, sizeof text,
                      "no entry holds %#010x: the table maps %s bytes up to %#010llx and the "
                      "address is %#llx bytes past that end",
                      address, report.in_virtual ? "virtual" : "physical",
                      static_cast<unsigned long long>(report.mapped_end),
                      static_cast<unsigned long long>(report.past_end));
    } else {
        std::snprintf(text, sizeof text, "no entry holds %#010x, which is in neither segment",
                      address);
    }
    lines.push_back(text);
    return lines;
}

}  // namespace mc::modloader
