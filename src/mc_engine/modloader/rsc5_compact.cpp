#include "rsc5_compact.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <utility>

#include "rsc5_placement.h"

namespace mc::modloader {

namespace {

// Keep the original wheel if packing exceeds either budget.
constexpr uint32_t kMaxPayload = 128u << 20;
constexpr uint32_t kMaxVirtual = 1u << 20;
constexpr uint32_t kMaxReferences = 8192;
constexpr uint32_t kMaxFits = 1u << 20;
constexpr uint32_t kDrawableType = 63;
constexpr uint32_t kVirtual = 0x50000000u, kPhysical = 0x60000000u;
constexpr uint32_t kHeapUnit = 32768;  // the streaming heap hands out no less for a block
constexpr uint32_t kAlign = 256;       // as the mod loader places a buffer
constexpr uint32_t kTail = 65536;      // kept free after the last buffer, as PadResourceTail does
constexpr uint32_t kMaxChunks = 32;
constexpr uint32_t kMaxShift = 9;      // 2 MiB blocks, the biggest a wheel is known to ship with

uint32_t Load(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
void Store(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v >> 24), p[1] = uint8_t(v >> 16), p[2] = uint8_t(v >> 8), p[3] = uint8_t(v);
}

struct Pointer {
    uint32_t at = 0;   // offset of the word in the virtual segment
    uint32_t low = 0;  // bits kept beside the address
};
struct Buffer {
    uint32_t begin = 0, end = 0;  // in the physical segment
    std::vector<Pointer> pointers;
    size_t unit = 0;
};
struct Unit {  // buffers that overlap move together
    uint32_t begin = 0, end = 0, to = 0;
    uint32_t size() const { return end - begin; }
};
struct Drawable {
    std::vector<Buffer> buffers;
    std::set<uint32_t> counts;
};

// Reads the virtual segment. A bad address sets `bad` and reads as zero.
struct Reader {
    const std::vector<uint8_t>& data;
    uint32_t size;
    bool bad = false;

    uint32_t At(uint32_t address, uint32_t bytes) {
        const uint32_t offset = address - kVirtual;
        if (address < kVirtual || offset >= size || bytes > size - offset) {
            bad = true;
            return 0;
        }
        return offset;
    }
    uint32_t U32(uint32_t address) {
        const uint32_t at = At(address, 4);
        return bad ? 0 : Load(data.data() + at);
    }
    uint32_t U16(uint32_t address) {
        const uint32_t at = At(address, 2);
        return bad ? 0 : (uint32_t(data[at]) << 8) | data[at + 1];
    }
};

// Every vertex and index buffer of the three LODs. A buffer states its address in its object (a vertex buffer twice, +8
// and +24; an index buffer at +8) and in the GPU descriptor the draw reads (word 6; word 7 is the size).
bool Collect(Reader& in, uint32_t segment, Drawable& out, std::string& why) {
    std::set<uint32_t> vertex_buffers, index_buffers, seen_models, seen_geometries;
    std::set<std::pair<uint32_t, uint32_t>> model_lists, geometry_lists;
    uint32_t left = kMaxReferences;
    auto visit = [&](auto& lists, uint32_t address, uint32_t count) {
        if (!count || !lists.emplace(address, count).second) return false;
        in.At(address, count * 4);
        if (count > left) {
            why = "too many model or geometry references";
            in.bad = true;
        }
        if (in.bad) return false;
        left -= count;
        return true;
    };
    for (uint32_t slot = 0; slot < 3 && !in.bad; ++slot) {
        const uint32_t lod = in.U32(kVirtual + 8 + slot * 4);
        if (lod == 0) continue;
        const uint32_t models = in.U32(lod), model_count = in.U16(lod + 4);
        if (!visit(model_lists, models, model_count)) continue;
        for (uint32_t m = 0; m < model_count && !in.bad; ++m) {
            const uint32_t model = in.U32(models + m * 4);
            if (!model || !seen_models.insert(model).second) continue;
            in.At(model, 10);
            const uint32_t geometries = in.U32(model + 4), geometry_count = in.U16(model + 8);
            if (!visit(geometry_lists, geometries, geometry_count)) continue;
            for (uint32_t g = 0; g < geometry_count && !in.bad; ++g) {
                const uint32_t geometry = in.U32(geometries + g * 4);
                if (!geometry || !seen_geometries.insert(geometry).second) continue;
                in.At(geometry, 56);
                out.counts.insert(geometry + 52 - kVirtual);
                for (uint32_t stream = 0; stream < 4; ++stream) {
                    if (const uint32_t buffer = in.U32(geometry + 12 + stream * 4)) vertex_buffers.insert(buffer);
                    if (const uint32_t buffer = in.U32(geometry + 28 + stream * 4)) index_buffers.insert(buffer);
                }
            }
        }
    }
    auto add = [&](uint32_t buffer, bool vertex) {
        const uint32_t stated = vertex ? buffer + 24 : buffer + 8;
        const uint32_t descriptor = in.U32(buffer + (vertex ? 28 : 12));
        const uint32_t address = in.U32(stated);
        const uint32_t word = in.U32(descriptor + 24), size_word = in.U32(descriptor + 28);
        const uint64_t drawn = vertex ? uint64_t(in.U16(buffer + 4)) * in.U32(buffer + 12) : uint64_t(in.U32(buffer + 4)) * 2;
        // The wheel writer uses 16-bit indices. Word 7 keeps the flags above its byte count.
        const uint32_t bytes = vertex ? size_word & 0x03FFFFFCu : size_word & 0x00FFFFFFu;
        if (!vertex && (bytes & 1u)) return false;
        const uint64_t size = std::max<uint64_t>(bytes, drawn);
        const uint32_t begin = address - kPhysical;
        if (in.bad || (word & ~3u) != address || (vertex && in.U32(buffer + 8) != address)) return false;
        if (address < kPhysical || begin >= segment || size > segment - begin) return false;
        Buffer found{begin, begin + static_cast<uint32_t>(size), {{stated - kVirtual, 0}, {descriptor + 24 - kVirtual, word & 3u}}};
        if (vertex) {
            found.pointers.push_back({buffer + 8 - kVirtual, 0});
            out.counts.insert(buffer + 4 - kVirtual);
        }
        out.buffers.push_back(std::move(found));
        return true;
    };
    bool ok = !in.bad;
    for (const uint32_t buffer : vertex_buffers) ok = ok && add(buffer, true);
    for (const uint32_t buffer : index_buffers) ok = ok && add(buffer, false);
    if (!ok && why.empty()) why = in.bad ? "a pointer leads out of the segment" : "a buffer does not read as expected";
    return ok && !out.buffers.empty();
}

// Puts the units into a segment cut into `chunks`, largest first, each where it leaves the least.
bool Place(const std::vector<Unit*>& order, const std::vector<uint32_t>& chunks, uint32_t size) {
    std::vector<std::pair<uint32_t, uint32_t>> room;
    uint32_t begin = 0;
    for (const uint32_t chunk : chunks) {
        const uint32_t end = std::min(begin + chunk, size - kTail);
        if (begin < end) room.emplace_back(begin, end);
        begin += chunk;
    }
    for (Unit* next : order) {
        Unit& unit = *next;
        std::pair<uint32_t, uint32_t>* best = nullptr;
        for (auto& r : room) {
            if (r.second - r.first >= unit.size() && (!best || r.second - r.first < best->second - best->first)) best = &r;
        }
        if (!best) return false;
        unit.to = best->first;
        best->first = std::min(best->second, (best->first + unit.size() + kAlign - 1) / kAlign * kAlign);
    }
    return true;
}

}  // namespace

Rsc5Compaction CompactPhysicalBuffers(Rsc5Resource& resource) {
    Rsc5Compaction out;
    const uint32_t vsize = resource.virtual_size, segment = resource.physical_size;
    out.before = out.after = segment;
    if (resource.data.size() > kMaxPayload) return out;
    if (resource.type != kDrawableType || segment <= 2 * kTail || resource.data.size() != size_t(vsize) + segment) return out;

    if (vsize > kMaxVirtual) {
        out.reason = "wheel metadata exceeds packing budget";
        return out;
    }
    Reader in{resource.data, vsize};
    Drawable drawable;
    if (!Collect(in, segment, drawable, out.reason)) return out;
    std::vector<Buffer>& buffers = drawable.buffers;

    // Verify that the relocation table covers every physical reference.
    std::set<uint32_t> known = std::move(drawable.counts);
    for (const Buffer& buffer : buffers) {
        for (const Pointer& pointer : buffer.pointers) known.insert(pointer.at);
    }
    for (uint32_t at = 0; at + 4 <= vsize; at += 4) {
        ++out.words_checked;
        const uint32_t word = Load(resource.data.data() + at);
        if (word >= kPhysical && word - kPhysical < segment && !known.contains(at)) {
            out.reason = "something else points at its buffers";
            return out;
        }
    }

    std::sort(buffers.begin(), buffers.end(), [](const Buffer& a, const Buffer& b) { return a.begin < b.begin; });
    std::vector<Unit> units;
    for (Buffer& buffer : buffers) {
        if (units.empty() || (buffer.begin != units.back().begin && buffer.begin >= units.back().end)) units.push_back({buffer.begin, buffer.end});
        else units.back().end = std::max(units.back().end, buffer.end);
        buffer.unit = units.size() - 1;
    }
    std::vector<Unit*> order;
    for (Unit& unit : units) order.push_back(&unit);
    std::stable_sort(order.begin(), order.end(), [](const Unit* a, const Unit* b) { return a->size() > b->size(); });
    uint32_t fits = kMaxFits;
    uint64_t least = kTail;
    for (const Unit& unit : units) least += unit.size();

    // Avoid moving allocations between pools. The virtual segment stays as it was.
    uint64_t large_bytes = 0;
    for (uint32_t chunk : PlacePhysicalSegment(resource.flag).chunks) {
        if (chunk >= kHeapUnit) large_bytes += chunk;
    }
    const size_t virtual_chunks = PlaceVirtualSegment(resource.flag).chunks.size();
    uint32_t size = 0, shift = 0;
    for (uint64_t want = (least + kHeapUnit - 1) / kHeapUnit * kHeapUnit; want < segment && want <= large_bytes && size == 0; want += kHeapUnit) {
        // The smallest blocks that do: the heap finds them more easily.
        for (shift = 3; shift <= kMaxShift; ++shift) {
            const uint64_t page = uint64_t(256) << shift;
            if (want % page != 0 || want / page > kMaxSegmentMantissa || (4096u << shift) < order.front()->size()) continue;
            const SegmentPlacement placement = PlaceSegment(static_cast<uint32_t>(want / page), shift);
            if (!placement.complete() || placement.chunks.empty() || placement.chunks.back() < kHeapUnit || placement.chunks.size() > kMaxChunks ||
                placement.chunks.size() + virtual_chunks > kMaxResourceChunks) {
                continue;
            }
            const size_t cost = units.size() * placement.chunks.size();
            if (cost > fits) {
                out.reason = "too many block layouts";
                return out;
            }
            fits -= static_cast<uint32_t>(cost);
            if (Place(order, placement.chunks, static_cast<uint32_t>(want))) {
                size = static_cast<uint32_t>(want);
                break;
            }
        }
    }
    if (size == 0) return out;

    std::vector<uint8_t> data(size_t(vsize) + size, 0);
    std::memcpy(data.data(), resource.data.data(), vsize);
    for (const Unit& unit : units) {
        std::memcpy(data.data() + vsize + unit.to, resource.data.data() + vsize + unit.begin, unit.size());
    }
    for (const Buffer& buffer : buffers) {
        const Unit* unit = &units[buffer.unit];
        for (const Pointer& pointer : buffer.pointers) {
            Store(data.data() + pointer.at, (kPhysical + unit->to + (buffer.begin - unit->begin)) | pointer.low);
        }
    }
    resource.data = std::move(data);
    resource.physical_size = size;
    resource.flag = (resource.flag & ~0x3FFF8000u) | (shift << 26) | ((size >> (shift + 8)) << 15);
    out.after = size;
    out.changed = true;
    return out;
}

Rsc5Compaction CompactResourceFile(std::string_view path, std::vector<uint8_t>& file, uint32_t& flag, uint32_t resource_type) {
    Rsc5Compaction out;
    // Other drawables can share the resource type but carry additional physical data.
    constexpr std::string_view rims = "resources/rims/", tires = "resources/tires/models/", model = "/body_lod_0.xrsc";
    if (path.starts_with(rims)) path.remove_prefix(rims.size());
    else if (path.starts_with(tires)) path.remove_prefix(tires.size());
    else return out;
    if (!path.ends_with(model)) return out;
    path.remove_suffix(model.size());
    if (path.empty() || path.find('/') != std::string_view::npos) return out;
    if (file.size() > kMaxPayload + 12 || file.size() < 12 || Load(file.data() + 8) != flag) return out;
    if (resource_type != kDrawableType || (flag & 0xC0000000u) != 0x80000000u) return out;
    Rsc5Resource resource;
    if (PlaceVirtualSegment(flag).declared > kMaxVirtual) return out;
    if (!ReadRsc5File(file, resource, out.reason) || resource.flag != flag) return out;
    out = CompactPhysicalBuffers(resource);
    if (!out.changed) return out;
    std::vector<uint8_t> packed;
    uint32_t packed_flag = 0;
    if (!BuildRsc5File(resource, packed, packed_flag, out.reason)) {
        out.changed = false;
        out.after = out.before;
        return out;
    }
    file = std::move(packed);
    flag = packed_flag;
    return out;
}

}  // namespace mc::modloader
