// A check of what the game maps of a resource flag (rsc5_placement.h), with no game. Build:
//   cmake --build <build dir> --target larecomp_rsc5_placement_test, then run it; exit 0 = passed.
// `--plant <name>` runs the same checks on a deliberately wrong version of the rule under test and must exit 1:
//   chunk-per-bit   the chunk count adds one chunk for every set bit below 8192 instead of one for the whole remainder
//   old-encoder     EncodeSegmentSize as it was: the finest page that holds the size, whether or not the game maps it in full
//   old-build       BuildRsc5File as it was: it packs whatever flag it is given
//   old-logger      the fixup log's reading of the chunk table as it was: entries from +0, never stopping at the counts
// The plain run also asks every planted version to fail, so a rule check that cannot tell it from the real one fails the run.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "fixup_table.h"
#include "rsc5.h"
#include "rsc5_placement.h"

using namespace mc::modloader;

namespace {

int g_checks = 0;
int g_failed = 0;
bool g_quiet = false;  // the planted run inside the plain run: its failures are the expected result

#define CHECK(cond)                                                \
  do {                                                             \
    ++g_checks;                                                    \
    if (!(cond)) {                                                 \
      ++g_failed;                                                  \
      if (!g_quiet) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
    }                                                              \
  } while (0)

using PlaceFn = std::function<SegmentPlacement(uint32_t mantissa, uint32_t shift)>;

// The rule the game's routines come to, stated without them: a segment is mapped in full when the part of its size
// below 8192 (below 4096 at shift 0, where the largest chunk is 4096 itself) has at most one bit set.
bool RuleMapsInFull(uint32_t mantissa, uint32_t shift) {
  const uint64_t size = uint64_t(mantissa) << (shift + 8);
  const uint64_t limit = shift == 0 ? 4096 : 8192;
  const uint64_t rest = size % limit;
  return (rest & (rest - 1)) == 0;
}

// Planted defect: one chunk for every set bit of what the whole chunks leave, instead of one chunk for all of it. Every
// size then maps in full, and 0xc000101f would be fine.
SegmentPlacement PlaceChunkPerBit(uint32_t mantissa, uint32_t shift) {
  SegmentPlacement out;
  out.mantissa = mantissa;
  out.shift = shift;
  out.declared = uint64_t(mantissa) << (shift + 8);
  const uint64_t largest = uint64_t(4096) << shift;
  for (uint64_t i = 0; i < out.declared / largest; ++i) out.chunks.push_back(static_cast<uint32_t>(largest));
  const uint64_t rest = out.declared % largest;
  for (uint64_t bit = largest >> 1; bit != 0; bit >>= 1) {
    if (rest & bit) out.chunks.push_back(static_cast<uint32_t>(bit));
  }
  for (uint32_t chunk : out.chunks) out.mapped += chunk;
  return out;
}

// The 35 flags (other than the failing one) that the game was given in the tester's seven sessions: all of them are
// mapped in full.
constexpr uint32_t kFlagsTheGamePlaced[] = {
    0xc0001010, 0xc0001014, 0xc0001810, 0xc0001814, 0xc0001815, 0xc000181a, 0xc000182d, 0xc0002010, 0xc0002014,
    0xc0002016, 0xc0002018, 0xc0002019, 0xc000201c, 0xc000202b, 0xc0002810, 0xc0002812, 0xc0002813, 0xc0002814,
    0xc0002815, 0xc0002818, 0xc0002819, 0xc000281a, 0xc000281c, 0xc000281d, 0xc000281e, 0xc0003010, 0xc0003014,
    0xc0003018, 0xc00030c7, 0xc0003810, 0xc0003818, 0xc000381b, 0xc0004010, 0xc0004818, 0xc000503b,
};
constexpr uint32_t kFlagTheGameStoppedOn = 0xc000101f;

std::vector<uint32_t> Chunks(const SegmentPlacement& p) { return p.chunks; }

void CheckPlacement(const PlaceFn& place) {
  const auto virtual_of = [&](uint32_t flag) { return place(flag & 0x7FF, (flag >> 11) & 0xF); };
  const auto physical_of = [&](uint32_t flag) { return place((flag >> 15) & 0x7FF, (flag >> 26) & 0xF); };

  // The flag the tester's game stopped on: 31 pages of 1 KiB, so 0x7C00 declared, and a table of 0x4000 + 0x2000 +
  // 0x1000 that ends 0xC00 short. The fault address 0x50007820 is inside the declared size and outside the table.
  {
    const SegmentPlacement v = virtual_of(kFlagTheGameStoppedOn);
    CHECK(v.declared == 0x7C00);
    CHECK(Chunks(v) == (std::vector<uint32_t>{0x4000, 0x2000, 0x1000}));
    CHECK(v.mapped == 0x7000);
    CHECK(v.missing() == 0xC00);
    CHECK(!v.complete());
    const SegmentPlacement p = physical_of(kFlagTheGameStoppedOn);
    CHECK(p.declared == 0 && p.chunks.empty() && p.complete());
    CHECK(0x7820 < v.declared && 0x7820 >= v.mapped);
  }

  // What the game placed in the tester's sessions, all of it. 0xc000182d is the one with an odd tail: 0x16800 bytes,
  // of which the last 0x800 is a chunk of its own.
  for (uint32_t flag : kFlagsTheGamePlaced) {
    const SegmentPlacement v = virtual_of(flag);
    const SegmentPlacement p = physical_of(flag);
    CHECK(v.complete());
    CHECK(p.complete());
    CHECK(v.declared > 0);
  }
  CHECK(Chunks(virtual_of(0xc000182d)) == (std::vector<uint32_t>{0x8000, 0x8000, 0x4000, 0x2000, 0x800}));
  CHECK(Chunks(virtual_of(0xc0003810)) == (std::vector<uint32_t>{0x80000}));
  CHECK(Chunks(virtual_of(0xc0001810)) == (std::vector<uint32_t>{0x8000}));

  // Every (shift, page count) of both segments agrees with the rule stated on its own.
  int disagree = 0;
  for (uint32_t shift = 0; shift <= 15; ++shift) {
    for (uint32_t mantissa = 0; mantissa <= 0x7FF; ++mantissa) {
      const SegmentPlacement v = place(mantissa, shift);
      uint64_t sum = 0;
      for (uint32_t chunk : v.chunks) sum += chunk;
      const bool rule = RuleMapsInFull(mantissa, shift);
      // The two fields of a flag are the same rule: nothing but the field differs.
      const uint32_t flag_v = (shift << 11) | mantissa;
      const uint32_t flag_p = (shift << 26) | (mantissa << 15);
      if (v.complete() != rule || sum != v.mapped || virtual_of(flag_v).complete() != rule ||
          physical_of(flag_p).complete() != rule || Chunks(virtual_of(flag_v)) != Chunks(physical_of(flag_p))) {
        if (++disagree <= 3 && !g_quiet) std::printf("  shift %u, %u page(s) disagrees with the rule\n", shift, mantissa);
      }
    }
  }
  CHECK(disagree == 0);  // 32768 pairs, both fields

  // Physical segments: the failing size in the physical field is short the same way, and a flag with a good virtual
  // segment and a bad physical one is bad.
  {
    const uint32_t flag = (2u << 26) | (31u << 15) | (2u << 11) | 32u;  // virtual 0x8000, physical 0x7C00
    CHECK(virtual_of(flag).complete());
    CHECK(Chunks(physical_of(flag)) == (std::vector<uint32_t>{0x4000, 0x2000, 0x1000}));
    CHECK(physical_of(flag).missing() == 0xC00);
  }
}


// ---- the encoder: no flag it emits is one the game cannot map in full ----

using EncodeFn = std::function<bool(uint32_t size, uint32_t& mantissa, uint32_t& shift, uint32_t preferred)>;

// Planted defect: EncodeSegmentSize as it was before the game's chunk table was read: shift 3 first, then every coarser
// one, the first that holds the size.
bool EncodeLikeToday(uint32_t size, uint32_t& mantissa, uint32_t& shift, uint32_t preferred) {
  auto try_shift = [&](uint32_t candidate) {
    if (candidate < 3 || candidate > 15) return false;
    const uint32_t unit = 1u << (candidate + 8);
    const uint32_t count = (size + unit - 1) / unit;
    if (count > 0x7FFu) return false;
    mantissa = count;
    shift = candidate;
    return true;
  };
  if (preferred != 0 && try_shift(preferred)) return true;
  for (uint32_t candidate = 3; candidate <= 15; ++candidate) {
    if (try_shift(candidate)) return true;
  }
  return false;
}

// The smallest size of at least `size` that fits a flag at `shift` and that the game maps in full, by trying every page
// count in turn (the rule is RuleMapsInFull, not the header's search).
bool SmallestInFull(uint64_t size, uint32_t shift, uint64_t& out) {
  const uint64_t unit = uint64_t(256) << shift;
  for (uint64_t count = (size + unit - 1) / unit; count <= 0x7FF; ++count) {
    if (RuleMapsInFull(static_cast<uint32_t>(count), shift)) {
      out = count * unit;
      return true;
    }
  }
  return false;
}

void CheckEncoder(const EncodeFn& encode) {
  // The 2047 sizes in 2 KiB steps that shift 3 could write: none may come out as a flag the game maps short, and none may
  // grow when the size it first came to is already mapped in full.
  int unplaceable = 0, grown_needlessly = 0, too_small = 0, failed = 0, not_smallest = 0;
  for (uint32_t size = 2048; size < 4u * 1024 * 1024; size += 2048) {
    uint32_t mantissa = 0, shift = 0;
    if (!encode(size, mantissa, shift, 0)) {
      ++failed;
      continue;
    }
    const uint64_t encoded = uint64_t(mantissa) << (shift + 8);
    if (!RuleMapsInFull(mantissa, shift)) ++unplaceable;
    if (encoded < size) ++too_small;
    uint64_t today = 0;
    uint32_t old_m = 0, old_s = 0;
    EncodeLikeToday(size, old_m, old_s, 0);
    today = uint64_t(old_m) << (old_s + 8);
    if (RuleMapsInFull(old_m, old_s) && encoded != today) ++grown_needlessly;
    uint64_t smallest = 0;
    if (!SmallestInFull(size, shift, smallest) || smallest != encoded) ++not_smallest;
  }
  CHECK(failed == 0);
  CHECK(unplaceable == 0);
  CHECK(too_small == 0);
  CHECK(grown_needlessly == 0);
  CHECK(not_smallest == 0);

  // Sizes that are not whole pages, and every page class a caller can prefer.
  uint32_t seed = 12345;
  int bad = 0;
  for (int i = 0; i < 20000; ++i) {
    seed = seed * 1664525u + 1013904223u;
    const uint32_t size = 1 + (seed >> 8) % (8u * 1024 * 1024);
    const uint32_t preferred = (seed >> 4) % 17;  // 0 (none) to 16 (not a shift at all)
    uint32_t mantissa = 0, shift = 0;
    if (!encode(size, mantissa, shift, preferred)) {
      ++bad;
      continue;
    }
    if (!RuleMapsInFull(mantissa, shift) || (uint64_t(mantissa) << (shift + 8)) < size) ++bad;
  }
  CHECK(bad == 0);

  // The preferred page class is kept when the size fits it, and the largest a 32-bit size can be still writes.
  uint32_t mantissa = 0, shift = 0;
  CHECK(encode(0x7400, mantissa, shift, 3) && shift == 3 && (uint64_t(mantissa) << 11) == 0x8000);
  CHECK(encode(0x7400, mantissa, shift, 5) && shift == 5 && (uint64_t(mantissa) << 13) == 0x8000);
  CHECK(encode(0, mantissa, shift, 0) && mantissa == 0);
  CHECK(encode(0xFFFFFFFFu, mantissa, shift, 0) && shift == 14 && mantissa == 1024);
}

// Planted defect for BuildRsc5File: pack whatever flag it is given, as it used to.
void CheckBuild(bool require_placeable) {
  const auto resource_of = [](uint32_t flag) {
    Rsc5Resource resource;
    resource.type = 63;
    resource.flag = flag;
    resource.virtual_size = (flag & 0x7FFu) << (((flag >> 11) & 0xFu) + 8);
    resource.physical_size = ((flag >> 15) & 0x7FFu) << (((flag >> 26) & 0xFu) + 8);
    resource.data.assign(size_t(resource.virtual_size) + resource.physical_size, 0xAB);
    return resource;
  };
  std::vector<uint8_t> file;
  uint32_t out_flag = 0;
  std::string error;

  // The flag the tester's game stopped on is refused, with the sizes the game would map.
  Rsc5Resource bad_virtual = resource_of(0x8000101Fu);
  CHECK(!BuildRsc5File(bad_virtual, file, out_flag, error, require_placeable));
  CHECK(error.find("virtual") != std::string::npos && error.find("28672") != std::string::npos &&
        error.find("31744") != std::string::npos);

  // A bad physical segment too, whatever the virtual one is.
  Rsc5Resource bad_physical = resource_of(0x80000000u | (2u << 26) | (31u << 15) | (2u << 11) | 32u);
  error.clear();
  CHECK(!BuildRsc5File(bad_physical, file, out_flag, error, require_placeable));
  CHECK(error.find("physical") != std::string::npos);

  // A flag the game places goes through: one frame or less compressed, more uncompressed.
  Rsc5Resource small = resource_of(0x80001810u);  // 0x8000 bytes of virtual segment
  CHECK(BuildRsc5File(small, file, out_flag, error));
  CHECK((out_flag & 0xC0000000u) == 0xC0000000u && file.size() > 20);
  Rsc5Resource large = resource_of(0x80001811u);  // 0x8800: more than one LZX frame
  CHECK(BuildRsc5File(large, file, out_flag, error));
  CHECK((out_flag & 0xC0000000u) == 0x80000000u && file.size() == 12 + 0x8800u);

  // The switch that lets it through unchanged is only for the mod loader's own switch (model_mods_repair_placement off).
  Rsc5Resource unchecked = resource_of(0x8000101Fu);
  CHECK(BuildRsc5File(unchecked, file, out_flag, error, false));
}

// Every route that changes a segment's size writes a flag the game maps in full.
void CheckSegmentRoutes() {
  int bad = 0;
  for (uint32_t shift = 3; shift <= 15; ++shift) {
    for (uint32_t size = 0x100; size < 0x40000; size += 0x300) {
      for (int physical = 0; physical < 2; ++physical) {
        Rsc5Resource resource;
        resource.type = 63;
        resource.flag = 0;
        resource.virtual_size = physical ? 0x1000 : size;
        resource.physical_size = physical ? size : 0;
        resource.data.assign(size_t(resource.virtual_size) + resource.physical_size, 1);
        std::string error;
        const bool ok = physical ? SetPhysicalPageShift(resource, shift, error)
                                 : SetVirtualPageShift(resource, shift, error);
        if (!ok) continue;  // a size the page cannot write at all is refused
        const uint32_t now = physical ? resource.physical_size : resource.virtual_size;
        if (!FlagPlaceable(resource.flag) || now < size ||
            resource.data.size() != size_t(resource.virtual_size) + resource.physical_size) {
          ++bad;
        }
      }
    }
  }
  CHECK(bad == 0);

  // Growing a segment by a few bytes lands on a size the game maps in full, with the bytes to match.
  for (uint32_t extra = 1; extra < 0x6000; extra += 0x1D1) {
    Rsc5Resource resource;
    resource.type = 63;
    resource.flag = 0x2u | (3u << 11) | (2u << 15) | (3u << 26);  // 0x1000 virtual, 0x1000 physical
    resource.virtual_size = 0x1000;
    resource.physical_size = 0x1000;
    resource.data.assign(0x2000, 7);
    std::string error;
    CHECK(GrowVirtualSegment(resource, extra, error));
    CHECK(GrowPhysicalSegment(resource, extra, error));
    CHECK(FlagPlaceable(resource.flag));
    CHECK(resource.data.size() == size_t(resource.virtual_size) + resource.physical_size);
  }
}

// ---- the fixup log: the chunk table read the way the game lays it out ----

// The table of the tester's fixup stop (address 0x50007820), word by word as it lay in guest memory: 3 virtual chunks and no
// physical (word 0), three entries {built for, landed at, size}, then stale words of the slot. Rebuilt from the lines the old
// log printed, whose column "size" of entry i is word 3i, "built for" word 3i+1 and "landed at" word 3i+2.
constexpr uint32_t kTableWords[] = {
    0x00030000, 0x50000000, 0xbcaf8000, 0x00004000, 0x50004000, 0xbcaee000, 0x00002000, 0x50006000, 0xbca97000,
    0x00001000, 0x50180000, 0xb21a0000, 0x00080000, 0x50200000, 0xb2220000, 0x00080000, 0x50280000, 0xb7ca0000,
    0x00080000, 0x50300000, 0xb7d20000, 0x00080000, 0x50380000, 0xb4da0000, 0x00080000, 0x50400000, 0xb4e20000,
    0x00080000, 0x50480000, 0xb3ea0000, 0x00080000, 0x50500000, 0xb3f20000, 0x00080000, 0x50580000, 0xb3fa0000,
};
constexpr uint32_t kFaultAddress = 0x50007820;

std::vector<uint8_t> BigEndian(const uint32_t* words, size_t count) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i < count; ++i) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(words[i] >> shift));
  }
  return out;
}

// What a reading of the table says, whichever way it reads.
struct TableView {
  size_t entries = 0;
  uint64_t virtual_bytes = 0;
  int holder = -1;
  uint64_t past_end = 0;
};
using ReadFn = std::function<TableView(const std::vector<uint8_t>& bytes, uint32_t address)>;

TableView ReadRight(const std::vector<uint8_t>& bytes, uint32_t address) {
  const FixupTableReport report = DescribeFixupTable(bytes.data(), bytes.size(), address);
  return {report.entries.size(), report.virtual_bytes, report.holder, report.past_end};
}

// Planted defect: the log as it was. Entries from +0 with a stride of twelve (column "size" first), never stopping at the
// counts, the sum of what it took for sizes, and "holds it" on every entry whose misread range covers the address.
TableView ReadFromZero(const std::vector<uint8_t>& bytes, uint32_t address) {
  TableView view;
  std::vector<uint8_t> padded = bytes;
  padded.resize(std::max<size_t>(padded.size(), 16 * 12), 0);
  for (uint32_t i = 0; i < 16; ++i) {
    const uint32_t size = FixupBe32(&padded[i * 12]);
    const uint32_t declared = FixupBe32(&padded[i * 12 + 4]);
    if (declared == 0 && size == 0) break;
    if ((declared & 0xF0000000u) == 0x50000000u) view.virtual_bytes += size;
    if (view.holder < 0 && address >= declared && address < declared + size) view.holder = static_cast<int>(i);
    ++view.entries;
  }
  return view;
}

void CheckLogger(const ReadFn& read) {
  const std::vector<uint8_t> table = BigEndian(kTableWords, sizeof kTableWords / sizeof kTableWords[0]);

  // The table maps 0x4000 + 0x2000 + 0x1000 and has three entries, whatever follows them in the slot; no entry holds the
  // address, which is 0x820 past the end of what the table maps.
  const TableView view = read(table, kFaultAddress);
  CHECK(view.entries == 3);
  CHECK(view.virtual_bytes == 0x7000);
  CHECK(view.holder == -1);
  CHECK(view.past_end == 0x820);

  // An address a chunk does hold names that chunk and is not past anything.
  const TableView inside = read(table, 0x50004800);
  CHECK(inside.holder == 1 && inside.past_end == 0);
}

// The pieces of the report and its lines (only the reading that is meant to stay).
void CheckLoggerReport() {
  const std::vector<uint8_t> table = BigEndian(kTableWords, sizeof kTableWords / sizeof kTableWords[0]);
  const FixupTableReport report = DescribeFixupTable(table.data(), table.size(), kFaultAddress);
  CHECK(report.readable && report.counts_fit);
  CHECK(report.virtual_count == 3 && report.physical_count == 0);
  CHECK(report.entries.size() == 3);
  CHECK(report.entries[0].built_for == 0x50000000 && report.entries[0].landed_at == 0xbcaf8000 &&
        report.entries[0].size == 0x4000);
  CHECK(report.entries[1].built_for == 0x50004000 && report.entries[1].landed_at == 0xbcaee000 &&
        report.entries[1].size == 0x2000);
  CHECK(report.entries[2].built_for == 0x50006000 && report.entries[2].landed_at == 0xbca97000 &&
        report.entries[2].size == 0x1000);
  CHECK(report.entries[0].is_virtual && report.entries[2].is_virtual);
  CHECK(report.physical_bytes == 0);
  CHECK(report.in_virtual && !report.in_physical && report.mapped_end == 0x50007000);

  const std::vector<std::string> lines = FormatFixupTable(report, kFaultAddress);
  CHECK(lines.size() == 5);  // the totals, three entries, the verdict
  CHECK(lines.front().find("28672 virtual") != std::string::npos);
  CHECK(lines.back().find("no entry holds 0x50007820") != std::string::npos);
  CHECK(lines.back().find("0x820 bytes past") != std::string::npos);
  for (const std::string& line : lines) CHECK(line.find("<-- holds it") == std::string::npos);

  // Physical chunks follow the virtual ones; an address after the physical ones is measured from 0x60000000 up.
  const uint32_t words[] = {0x00010001, 0x50000000, 0xA0000000, 0x00008000, 0x60000000, 0xB0000000, 0x00004000};
  const std::vector<uint8_t> mixed = BigEndian(words, 7);
  const FixupTableReport both = DescribeFixupTable(mixed.data(), mixed.size(), 0x60004100);
  CHECK(both.virtual_count == 1 && both.physical_count == 1 && both.entries.size() == 2);
  CHECK(both.entries[0].is_virtual && !both.entries[1].is_virtual);
  CHECK(both.virtual_bytes == 0x8000 && both.physical_bytes == 0x4000);
  CHECK(both.holder == -1 && both.in_physical && both.past_end == 0x100);
  CHECK(DescribeFixupTable(mixed.data(), mixed.size(), 0x60003FFF).holder == 1);

  // An address in neither segment, counts that do not fit the slot, bytes shorter than the counts, no bytes at all.
  CHECK(!DescribeFixupTable(mixed.data(), mixed.size(), 0x82000000).in_virtual);
  const uint32_t huge[] = {0x007D0001, 0x50000000, 0xA0000000, 0x00008000};
  const std::vector<uint8_t> too_many = BigEndian(huge, 4);
  const FixupTableReport many = DescribeFixupTable(too_many.data(), too_many.size(), kFaultAddress);
  CHECK(many.readable && !many.counts_fit && many.entries.empty());
  const FixupTableReport cut = DescribeFixupTable(table.data(), 4 + 12 * 2 + 5, kFaultAddress);
  CHECK(cut.entries.size() == 2 && !cut.counts_fit);
  CHECK(!DescribeFixupTable(table.data(), 3, kFaultAddress).readable);
  CHECK(!DescribeFixupTable(nullptr, 0, kFaultAddress).readable);
}

}  // namespace

int main(int argc, char** argv) {
  std::string plant;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--plant") == 0 && i + 1 < argc) plant = argv[++i];
  }

  if (plant == "chunk-per-bit") {
    CheckPlacement(PlaceChunkPerBit);
  } else if (plant == "old-encoder") {
    CheckEncoder(EncodeLikeToday);
  } else if (plant == "old-build") {
    CheckBuild(false);
  } else if (plant == "old-logger") {
    CheckLogger(ReadFromZero);
  } else if (!plant.empty()) {
    std::printf("unknown planted defect '%s'\n", plant.c_str());
    return 2;
  } else {
    CheckPlacement([](uint32_t m, uint32_t s) { return PlaceSegment(m, s); });
    CheckEncoder([](uint32_t size, uint32_t& m, uint32_t& s, uint32_t preferred) {
      return EncodeSegmentSize(size, m, s, preferred);
    });
    CheckBuild(true);
    CheckSegmentRoutes();
    CheckLogger(ReadRight);
    CheckLoggerReport();

    // Today's encoder writes 512 of those 2047 sizes as a flag the game maps short (counted on its own by the notes'
    // script); the planted defects have to be told apart from the real thing.
    {
      int short_today = 0;
      for (uint32_t size = 2048; size < 4u * 1024 * 1024; size += 2048) {
        uint32_t m = 0, s = 0;
        EncodeLikeToday(size, m, s, 0);
        if (!RuleMapsInFull(m, s)) ++short_today;
      }
      CHECK(short_today == 512);
    }
    const struct {
      const char* name;
      std::function<void()> run;
    } planted[] = {
        {"chunk-per-bit", [] { CheckPlacement(PlaceChunkPerBit); }},
        {"old-encoder", [] { CheckEncoder(EncodeLikeToday); }},
        {"old-build", [] { CheckBuild(false); }},
        {"old-logger", [] { CheckLogger(ReadFromZero); }},
    };
    for (const auto& defect : planted) {
      const int before = g_failed;
      const int checks_before = g_checks;
      g_quiet = true;
      defect.run();
      g_quiet = false;
      const int caught = g_failed - before;
      g_failed = before;  // the planted run's failures are the expected result, not this run's
      g_checks = checks_before;
      if (caught == 0) std::printf("the planted defect '%s' was not caught\n", defect.name);
      CHECK(caught > 0);
    }
  }

  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
