// Checks of rsc5_compact.h on made-up wheels, with no game:
//   cmake --build <build dir> --target larecomp_rsc5_compact_test, then run <build dir>/larecomp_rsc5_compact_test (exit 0 = passed).

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "rsc5_compact.h"
#include "rsc5_placement.h"

using namespace mc::modloader;

namespace {

int g_checks = 0, g_failed = 0;

#define CHECK(cond)                                                \
  do {                                                             \
    ++g_checks;                                                    \
    if (!(cond)) {                                                 \
      ++g_failed;                                                  \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
    }                                                              \
  } while (0)

constexpr uint32_t kVirtual = 0x50000000u, kPhysical = 0x60000000u, kVirtualSize = 4096;

struct Shape {
  uint32_t vertex_at, vertices, index_at, indices;
  uint32_t spare = 0;  // bytes the vertex descriptor states beyond what is drawn
};

struct Wheel {
  Rsc5Resource resource;

  void U32(uint32_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) resource.data[at + i] = uint8_t(v >> (24 - 8 * i));
  }
  void U16(uint32_t at, uint32_t v) {
    resource.data[at] = uint8_t(v >> 8);
    resource.data[at + 1] = uint8_t(v);
  }
  uint32_t Read(uint32_t at) const {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v = (v << 8) | resource.data[at + i];
    return v;
  }
};

constexpr uint32_t Geometry(size_t i) { return 512 + uint32_t(i) * 256; }
constexpr uint32_t VertexBuffer(size_t i) { return Geometry(i) + 80; }
constexpr uint32_t VertexGpu(size_t i) { return Geometry(i) + 112; }
constexpr uint32_t IndexBuffer(size_t i) { return Geometry(i) + 160; }
constexpr uint32_t IndexGpu(size_t i) { return Geometry(i) + 192; }

// One LOD, one model, a geometry for each shape, in a physical segment of `pages` pages of 256 << shift.
Wheel Make(const std::vector<Shape>& shapes, uint32_t pages, uint32_t shift) {
  Wheel w;
  w.resource.type = 63;
  w.resource.flag = 0x80000000u | (shift << 26) | (pages << 15) | (kVirtualSize >> 8);
  w.resource.virtual_size = kVirtualSize;
  w.resource.physical_size = pages << (shift + 8);
  w.resource.data.assign(size_t(kVirtualSize) + w.resource.physical_size, 0);
  w.U32(8, kVirtual + 64);
  w.U32(64, kVirtual + 80);
  w.U16(68, 1);
  w.U32(80, kVirtual + 96);
  w.U32(100, kVirtual + 128);
  w.U16(104, uint32_t(shapes.size()));
  for (size_t i = 0; i < shapes.size(); ++i) {
    const Shape& s = shapes[i];
    w.U32(128 + uint32_t(i) * 4, kVirtual + Geometry(i));
    w.U32(Geometry(i) + 12, kVirtual + VertexBuffer(i));
    w.U32(Geometry(i) + 28, kVirtual + IndexBuffer(i));
    w.U32(Geometry(i) + 44, s.indices);
    w.U16(Geometry(i) + 52, s.vertices);
    w.U16(Geometry(i) + 54, 3);
    w.U16(VertexBuffer(i) + 4, s.vertices);
    w.U32(VertexBuffer(i) + 8, kPhysical + s.vertex_at);
    w.U32(VertexBuffer(i) + 12, 28);
    w.U32(VertexBuffer(i) + 24, kPhysical + s.vertex_at);
    w.U32(VertexBuffer(i) + 28, kVirtual + VertexGpu(i));
    w.U32(VertexGpu(i) + 24, (kPhysical + s.vertex_at) | 3);
    w.U32(VertexGpu(i) + 28, 0x10000002u | (s.vertices * 28 + s.spare));
    w.U32(IndexBuffer(i) + 4, s.indices);
    w.U32(IndexBuffer(i) + 8, kPhysical + s.index_at);
    w.U32(IndexBuffer(i) + 12, kVirtual + IndexGpu(i));
    w.U32(IndexGpu(i) + 24, kPhysical + s.index_at);
    w.U32(IndexGpu(i) + 28, s.indices * 2);
    for (uint32_t b = 0; b < s.vertices * 28 + s.spare; ++b) w.resource.data[kVirtualSize + s.vertex_at + b] = uint8_t(b * 7 + b / 251 + i);
    for (uint32_t b = 0; b < s.indices * 2; ++b) w.resource.data[kVirtualSize + s.index_at + b] = uint8_t(b * 3 + b / 241 + i);
  }
  return w;
}

bool InsideOneChunk(const Rsc5Resource& r, uint32_t at, uint32_t bytes) {
  uint32_t begin = 0;
  for (const uint32_t chunk : PlacePhysicalSegment(r.flag).chunks) {
    if (at >= begin && at + bytes <= begin + chunk) return true;
    begin += chunk;
  }
  return false;
}

// Every buffer holds the bytes it held, all its addresses agree, and it sits inside one block.
void CheckSameWheel(const Wheel& before, const Wheel& after, const std::vector<Shape>& shapes) {
  CHECK(FlagPlaceable(after.resource.flag));
  CHECK(PlacePhysicalSegment(after.resource.flag).declared == after.resource.physical_size);
  CHECK(after.resource.data.size() == size_t(kVirtualSize) + after.resource.physical_size);
  for (size_t i = 0; i < shapes.size(); ++i) {
    const uint32_t v = after.Read(VertexBuffer(i) + 24), x = after.Read(IndexBuffer(i) + 8);
    CHECK(after.Read(VertexBuffer(i) + 8) == v && after.Read(VertexGpu(i) + 24) == (v | 3));
    CHECK(after.Read(IndexGpu(i) + 24) == x);
    const uint32_t bytes[2] = {shapes[i].vertices * 28 + shapes[i].spare, shapes[i].indices * 2};
    const uint32_t from[2] = {shapes[i].vertex_at, shapes[i].index_at}, to[2] = {v - kPhysical, x - kPhysical};
    for (int b = 0; b < 2; ++b) {
      const bool fits = to[b] + bytes[b] + 65536 <= after.resource.physical_size;
      CHECK(fits);
      CHECK(InsideOneChunk(after.resource, to[b], bytes[b]));
      const auto old = before.resource.data.begin() + kVirtualSize + from[b];
      CHECK(fits && std::equal(old, old + bytes[b], after.resource.data.begin() + kVirtualSize + to[b]));
    }
  }
}

}  // namespace

int main() {
  {
    Wheel small = Make({{0x100, 100, 0x2000, 300}}, 16, 6);
    CHECK(CompactPhysicalBuffers(small.resource).changed);
    CHECK(small.resource.physical_size == 96 * 1024);
    CHECK(PlacePhysicalSegment(small.resource.flag).chunks == std::vector<uint32_t>(3, 32768));
    Wheel small_pool = Make({{0x100, 100, 0x2000, 300}}, 256, 2);
    CHECK(!CompactPhysicalBuffers(small_pool.resource).changed);
  }
  {
    Wheel flagged = Make({{0x100, 100, 0x2000, 300}}, 16, 6);
    flagged.U32(IndexGpu(0) + 28, 0xA5000258);
    CHECK(CompactPhysicalBuffers(flagged.resource).changed);
    CHECK(flagged.Read(IndexGpu(0) + 28) == 0xA5000258);
    Wheel odd = Make({{0x100, 100, 0x2000, 300}}, 16, 6);
    odd.U32(IndexGpu(0) + 28, 601);
    CHECK(!CompactPhysicalBuffers(odd.resource).changed);
  }
  // A wheel as a tool leaves it: 10 MiB in 2 MiB blocks, each buffer at the start of the next block.
  const std::vector<Shape> spread = {{0x40000, 24675, 0x200000, 65535}, {0x400000, 9000, 0x600000, 30000}, {0x800000, 0, 0x800100, 0}};
  {
    const Wheel before = Make(spread, 80, 9);
    Wheel after = before;
    const Rsc5Compaction done = CompactPhysicalBuffers(after.resource);
    CHECK(done.changed && done.before == 10u << 20 && done.after == after.resource.physical_size);
    CHECK(done.after <= 1280u << 10);
    CheckSameWheel(before, after, spread);
    CHECK(!CompactPhysicalBuffers(after.resource).changed);  // nothing left to gain
  }
  {
    // The bytes a descriptor states beyond the drawn vertices stay with the buffer, and two buffers over the same bytes stay so.
    const std::vector<Shape> shapes = {{0x100000, 1000, 0x200000, 3000, 5600}, {0x100000 + 28 * 100, 200, 0x200000 + 64, 300}};
    const Wheel before = Make(shapes, 64, 8);
    Wheel after = before;
    // Make writes the second over the first, so both read what the file holds.
    CHECK(CompactPhysicalBuffers(after.resource).changed);
    CheckSameWheel(before, after, shapes);
    CHECK(after.Read(VertexBuffer(1) + 24) - after.Read(VertexBuffer(0) + 24) == 2800);
  }
  {
    std::vector<Shape> shapes = spread;
    shapes[0].vertices = 0x6063;
    Wheel wheel = Make(shapes, 80, 9);
    CHECK(CompactPhysicalBuffers(wheel.resource).changed);
    CHECK(wheel.Read(Geometry(0) + 52) == 0x60630003u);
  }
  // What must stay exactly as it was, and whether it says why.
  auto untouched = [](Wheel wheel, bool reason) {
    const std::vector<uint8_t> data = wheel.resource.data;
    const uint32_t flag = wheel.resource.flag;
    const Rsc5Compaction done = CompactPhysicalBuffers(wheel.resource);
    CHECK(!done.changed && done.before == done.after);
    CHECK(wheel.resource.data == data && wheel.resource.flag == flag);
    CHECK(done.reason.empty() != reason);
  };
  {
    Wheel w = Make({{256, 0, 8192, 300}, {256, 400, 10240, 300}}, 16, 6);
    w.U32(12, kVirtual + 64);
    w.U32(16, kVirtual + 64);
    const auto packed = CompactPhysicalBuffers(w.resource);
    CHECK(packed.changed && packed.words_checked == kVirtualSize / 4);
    CHECK(w.Read(VertexBuffer(0) + 24) == w.Read(VertexBuffer(1) + 24));
  }
  {
    Wheel big = Make({{256, 100, 8192, 300}}, 16, 6);
    big.resource.virtual_size = 2u << 20;
    big.resource.flag = (big.resource.flag & ~0x7FFFu) | (9u << 11) | 16u;
    big.resource.data.insert(big.resource.data.begin() + kVirtualSize, (2u << 20) - kVirtualSize, 0);
    const auto original = big.resource.data;
    const auto result = CompactPhysicalBuffers(big.resource);
    CHECK(!result.changed && !result.words_checked && big.resource.data == original);
  }
  {
    Wheel large = Make({{0x100, 100, 0x2000, 300}}, 16, 6);
    large.resource.virtual_size = 65536;
    large.resource.flag = (large.resource.flag & ~0x7FFFu) | 256;
    large.resource.data.insert(large.resource.data.begin() + kVirtualSize, 65536 - kVirtualSize, 0);
    large.U32(100, kVirtual + 4096);
    large.U16(104, 8192);
    large.U32(4096, kVirtual + Geometry(0));
    untouched(large, true);
  }
  Wheel wheel = Make(spread, 80, 9);
  wheel.U32(3000, kPhysical + 0x40000);
  untouched(wheel, true);
  wheel = Make(spread, 80, 9);
  wheel.U32(VertexGpu(1) + 24, kPhysical + 0x40000);
  untouched(wheel, true);
  wheel = Make(spread, 80, 9);
  wheel.U32(IndexGpu(1) + 28, 0x7FFFFFFF);
  untouched(wheel, true);
  wheel = Make(spread, 80, 9);
  wheel.U32(100, kVirtual + 0x100000);
  untouched(wheel, true);
  wheel = Make(spread, 80, 9);
  wheel.resource.type = 6;
  untouched(wheel, false);
  untouched(Make({{0x100, 100, 0x2000, 300}}, 4, 7), false);  // 128 KiB

  {
    // As a file: the flag beside it and the one inside both change.
    Wheel made = Make(spread, 80, 9);
    std::vector<uint8_t> file;
    uint32_t flag = 0;
    std::string error;
    CHECK(BuildRsc5File(made.resource, file, flag, error));
    const std::vector<uint8_t> original = file;
    const uint32_t original_flag = flag;
    constexpr auto rim = "resources/rims/test/body_lod_0.xrsc";
    CHECK(!CompactResourceFile(rim, file, flag, 83).changed && file == original && flag == original_flag);
    for (auto path : {"resources/vehicle/test/body_lod_0.xrsc", "resources/rims/test/other/body_lod_0.xrsc"}) {
      auto copy = file;
      auto key = flag;
      CHECK(!CompactResourceFile(path, copy, key, 63).changed && copy == original && key == original_flag);
    }
    CHECK(CompactResourceFile(rim, file, flag, 63).changed && flag != original_flag && file.size() < original.size());
    Rsc5Resource read;
    CHECK(ReadRsc5File(file, read, error) && read.flag == flag && read.type == 63);
  }
  std::printf("rsc5_compact: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
