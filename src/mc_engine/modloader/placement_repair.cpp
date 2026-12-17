#include "placement_repair.h"

#include <cstdio>

#include "rsc5_placement.h"
#include "xcompress.h"

namespace mc::modloader {

namespace {

constexpr uint32_t kRsc5Magic = 0x05435352u;
constexpr size_t kCompressedHeader = 20;    // magic, type, flag, XCompress marker, stream length
constexpr size_t kUncompressedHeader = 12;  // magic, type, flag
// The same ceiling FixXCompressMarker puts on a decoded resource: far past what the game's heaps hold, and it keeps a
// corrupt flag word from sizing a buffer.
constexpr uint64_t kMaxResourceBytes = uint64_t(64) << 20;

uint32_t LoadBE32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

}  // namespace

std::string DescribePlacement(uint32_t flag) {
    const SegmentPlacement segments[2] = {PlaceVirtualSegment(flag), PlacePhysicalSegment(flag)};
    std::string out;
    char text[192];
    for (int which = 0; which < 2; ++which) {
        if (segments[which].complete()) continue;
        std::snprintf(text, sizeof text, "the %s segment holds %llu bytes and the game maps %llu",
                      which == 0 ? "virtual" : "physical",
                      static_cast<unsigned long long>(segments[which].declared),
                      static_cast<unsigned long long>(segments[which].mapped));
        if (!out.empty()) out += ", ";
        out += text;
    }
    const size_t chunks = segments[0].chunks.size() + segments[1].chunks.size();
    if (chunks > kMaxResourceChunks) {
        std::snprintf(text, sizeof text,
                      "its segments take %zu chunks (virtual %zu, physical %zu) and the game's table holds %u",
                      chunks, segments[0].chunks.size(), segments[1].chunks.size(), kMaxResourceChunks);
        if (!out.empty()) out += ", ";
        out += text;
    }
    return out;
}

bool PadToPlaceable(Rsc5Resource& resource, std::string& error) {
    const uint32_t flag = resource.flag;
    const SegmentPlacement virtual_segment = PlaceVirtualSegment(flag);
    const SegmentPlacement physical_segment = PlacePhysicalSegment(flag);
    if (virtual_segment.declared != resource.virtual_size ||
        physical_segment.declared != resource.physical_size ||
        resource.data.size() != size_t(resource.virtual_size) + resource.physical_size) {
        error = "the flag and the segment sizes do not agree";
        return false;
    }

    SegmentEncoding virtual_out, physical_out;
    if (!ChoosePlaceablePair(resource.virtual_size, virtual_segment.shift, resource.physical_size,
                             physical_segment.shift, virtual_out, physical_out)) {
        error = DescribePlacement(flag) + ", and no larger sizes can be written in a flag that fits its chunk table";
        return false;
    }
    const uint32_t virtual_size = static_cast<uint32_t>(virtual_out.bytes);
    const uint32_t physical_size = static_cast<uint32_t>(physical_out.bytes);
    uint32_t flag_out = (flag & ~0x7FFFu) | (virtual_out.shift << 11) | virtual_out.mantissa;
    flag_out = (flag_out & ~0x3FFF8000u) | (physical_out.shift << 26) | (physical_out.mantissa << 15);

    // The zeros go at the end of each segment, so nothing inside either one moves.
    resource.data.insert(resource.data.begin() + resource.virtual_size, virtual_size - resource.virtual_size, 0);
    resource.data.resize(size_t(virtual_size) + physical_size, 0);
    resource.virtual_size = virtual_size;
    resource.physical_size = physical_size;
    resource.flag = flag_out;
    return true;
}

PlacementRepair RepairResourcePlacement(std::vector<uint8_t>& file, uint32_t& flag,
                                        uint32_t resource_type, std::string& error) {
    if ((flag & 0x80000000u) == 0 || FlagPlaceable(flag)) return PlacementRepair::kUnchanged;

    Rsc5Resource resource;
    resource.type = resource_type;
    resource.flag = flag;
    resource.virtual_size = static_cast<uint32_t>(PlaceVirtualSegment(flag).declared);
    resource.physical_size = static_cast<uint32_t>(PlacePhysicalSegment(flag).declared);
    const uint64_t total = uint64_t(resource.virtual_size) + resource.physical_size;
    if (total == 0 || total > kMaxResourceBytes) {
        error = "its segments declare " + std::to_string(total) + " bytes";
        return PlacementRepair::kRefused;
    }

    if (flag & 0x40000000u) {
        if (file.size() <= kCompressedHeader || LoadBE32(file.data()) != kRsc5Magic) {
            error = "a compressed resource without its RSC5 header";
            return PlacementRepair::kRefused;
        }
        const size_t length = LoadBE32(file.data() + 16);
        if (length == 0 || length > file.size() - kCompressedHeader) {
            error = "the stream length at +16 does not fit the file";
            return PlacementRepair::kRefused;
        }
        if (!LzxDecompress(file.data() + kCompressedHeader, length, resource.data, static_cast<size_t>(total))) {
            error = "the stream does not decompress to the sizes in the flag word";
            return PlacementRepair::kRefused;
        }
    } else {
        if (file.size() != kUncompressedHeader + total) {
            error = "the file is " + std::to_string(file.size()) + " bytes where its flag wants " +
                    std::to_string(kUncompressedHeader + total);
            return PlacementRepair::kRefused;
        }
        resource.data.assign(file.begin() + kUncompressedHeader, file.end());
    }

    if (!PadToPlaceable(resource, error)) return PlacementRepair::kRefused;

    std::vector<uint8_t> packed;
    uint32_t packed_flag = 0;
    if (!BuildRsc5File(resource, packed, packed_flag, error)) return PlacementRepair::kRefused;
    file = std::move(packed);
    flag = packed_flag;
    return PlacementRepair::kRepaired;
}

PlacementOutcome VetPlacement(std::vector<uint8_t>& file, uint32_t& flag, uint32_t resource_type,
                              bool repair, bool load_refused) {
    PlacementOutcome out;
    out.old_flag = flag;
    if (!repair || (flag & 0x80000000u) == 0 || FlagPlaceable(flag)) return out;
    out.problem = DescribePlacement(flag);
    switch (RepairResourcePlacement(file, flag, resource_type, out.reason)) {
        case PlacementRepair::kUnchanged:
            out.problem.clear();
            return out;
        case PlacementRepair::kRepaired:
            out.verdict = PlacementVerdict::kRepaired;
            return out;
        case PlacementRepair::kRefused:
            break;
    }
    out.verdict = load_refused ? PlacementVerdict::kLetThrough : PlacementVerdict::kLeftOut;
    return out;
}

PlacementOutcome VetBareResource(Rsc5Resource& resource, bool repair, bool load_refused) {
    PlacementOutcome out;
    out.old_flag = resource.flag;
    if (!repair || FlagPlaceable(resource.flag)) return out;
    out.problem = DescribePlacement(resource.flag);
    if (PadToPlaceable(resource, out.reason)) {
        out.verdict = PlacementVerdict::kRepaired;
        return out;
    }
    out.verdict = load_refused ? PlacementVerdict::kLetThrough : PlacementVerdict::kLeftOut;
    return out;
}

Rpf3ResourceGate MakePlacementGate(bool repair, bool load_refused, PlacementReport report) {
    return [=](const std::string& path, std::vector<uint8_t>& data, uint32_t& flag, uint32_t resource_type) {
        const PlacementOutcome outcome = VetPlacement(data, flag, resource_type, repair, load_refused);
        if (outcome.verdict != PlacementVerdict::kFine && report) report(outcome, path, flag);
        return outcome.verdict != PlacementVerdict::kLeftOut;
    };
}

}  // namespace mc::modloader
