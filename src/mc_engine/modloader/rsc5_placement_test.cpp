// A check of what the game maps of a resource flag (rsc5_placement.h), with no game. Build:
//   cmake --build <build dir> --target larecomp_rsc5_placement_test, then run it; exit 0 = passed.
// `--plant <name>` runs the same checks on a deliberately wrong version of the rule under test and must exit 1:
//   chunk-per-bit   the chunk count adds one chunk for every set bit below 8192 instead of one for the whole remainder
//   old-encoder     EncodeSegmentSize as it was: the finest page that holds the size, whether or not the game maps it in full
//   old-build       BuildRsc5File as it was: it packs whatever flag it is given
//   old-logger      the fixup log's reading of the chunk table as it was: entries from +0, never stopping at the counts
//   repair-flag     the repair pads the data but leaves the flag as it was
//   repair-front    the repair puts the zeros at the start of the segment, which moves every pointer in it
//   no-count-rule     the placeable rule as it was before the chunk table's size was known: both segments mapped in full, in any
//                     number of chunks
//   no-count-encoder  EncodeSegmentSize with no limit on the chunks
//   no-count-repair   PadToPlaceable with no limit on the chunks
//   gate-forgets      the loader's decision for a resource it cannot repair lets it through while load_refused is off
// The plain run also asks every planted version to fail, so a rule check that cannot tell it from the real one fails the run.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "fixup_table.h"
#include "lzx_encode.h"
#include "placement_repair.h"
#include "rsc5.h"
#include "archive_key_test.h"
#include "rpf3.h"
#include "rsc5_placement.h"
#include "xcompress.h"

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

// A check that the rest of the block cannot go on without (it reads what the check found): leaves the do-while it is in.
#define REQUIRE(cond) \
  CHECK(cond);        \
  if (!(cond)) break

using PlaceFn = std::function<SegmentPlacement(uint32_t mantissa, uint32_t shift)>;

// The rule the game's routines come to, stated without them: a segment is mapped in full when the part of its size
// below 8192 (below 4096 at shift 0, where the largest chunk is 4096 itself) has at most one bit set.
bool RuleMapsInFull(uint32_t mantissa, uint32_t shift) {
  const uint64_t size = uint64_t(mantissa) << (shift + 8);
  const uint64_t limit = shift == 0 ? 4096 : 8192;
  const uint64_t rest = size % limit;
  return (rest & (rest - 1)) == 0;
}

// The chunks the game builds for a segment, stated without its routines: whole chunks of the largest size (4096 << shift),
// one more for each bit of what is left from 8192 up, and one for whatever is left below that (below 4096 at shift 0).
uint32_t RuleChunks(uint32_t mantissa, uint32_t shift) {
  const uint64_t size = uint64_t(mantissa) << (shift + 8);
  const uint64_t largest = uint64_t(4096) << shift;
  const uint64_t limit = shift == 0 ? 4096 : 8192;
  const uint64_t rest = size % largest;
  uint32_t chunks = static_cast<uint32_t>(size / largest);
  for (uint64_t bit = largest >> 1; bit >= limit; bit >>= 1) {
    if (rest & bit) ++chunks;
  }
  if (rest % limit != 0) ++chunks;
  return chunks;
}

// One segment is placeable on its own when the game maps it in full and the 128 entries of its chunk table hold it.
constexpr uint32_t kTableEntries = 128;
bool PlaceableAlone(uint32_t mantissa, uint32_t shift) {
  return RuleMapsInFull(mantissa, shift) && RuleChunks(mantissa, shift) <= kTableEntries;
}

// A flag is placeable when both its segments are mapped in full and the chunks of the two fit the table TOGETHER.
bool RulePlaceable(uint32_t flag) {
  const uint32_t vm = flag & 0x7FF, vs = (flag >> 11) & 0xF, pm = (flag >> 15) & 0x7FF, ps = (flag >> 26) & 0xF;
  return RuleMapsInFull(vm, vs) && RuleMapsInFull(pm, ps) && RuleChunks(vm, vs) + RuleChunks(pm, ps) <= kTableEntries;
}

// A flag with a resource's two segments (bit 31 only: no compression).
uint32_t FlagOf(uint32_t virtual_mantissa, uint32_t virtual_shift, uint32_t physical_mantissa, uint32_t physical_shift) {
  return 0x80000000u | (physical_shift << 26) | (physical_mantissa << 15) | (virtual_shift << 11) | virtual_mantissa;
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

// The 35 flags (other than the failing one) that a crash report's log shows the game was given: all of them are mapped in
// full, in at most 15 chunks.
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

  // The flag a crash report shows the game stopped on: 31 pages of 1 KiB, so 0x7C00 declared, and a table of 0x4000 +
  // 0x2000 + 0x1000 that ends 0xC00 short. The fault address 0x50007820 is inside the declared size and outside the table.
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

  // What the logged flags show the game placed, all of it. 0xc000182d is the one with an odd tail: 0x16800 bytes,
  // of which the last 0x800 is a chunk of its own.
  for (uint32_t flag : kFlagsTheGamePlaced) {
    const SegmentPlacement v = virtual_of(flag);
    const SegmentPlacement p = physical_of(flag);
    CHECK(v.complete());
    CHECK(p.complete());
    CHECK(v.declared > 0);
    CHECK(v.chunks.size() + p.chunks.size() <= 15);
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
      if (v.complete() != rule || sum != v.mapped || v.chunks.size() != RuleChunks(mantissa, shift) ||
          virtual_of(flag_v).complete() != rule ||
          physical_of(flag_p).complete() != rule || Chunks(virtual_of(flag_v)) != Chunks(physical_of(flag_p))) {
        if (++disagree <= 3 && !g_quiet) std::printf("  shift %u, %u page(s) disagrees with the rule\n", shift, mantissa);
      }
    }
  }
  CHECK(disagree == 0);  // 32768 pairs, both fields, the chunks counted as well as the bytes
  CHECK(kMaxResourceChunks == kTableEntries);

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

// Planted defect: EncodeSegmentSize with no limit on the chunks it takes.
bool EncodeWithoutCount(uint32_t size, uint32_t& mantissa, uint32_t& shift, uint32_t preferred) {
  return EncodeSegmentSize(size, mantissa, shift, preferred, 0xFFFFFFFFu);
}

// The smallest size of at least `size` that fits a flag at `shift`, that the game maps in full and whose chunks fit its
// table, by trying every page count in turn (the rule is PlaceableAlone, not the header's search).
bool SmallestInFull(uint64_t size, uint32_t shift, uint64_t& out) {
  const uint64_t unit = uint64_t(256) << shift;
  for (uint64_t count = (size + unit - 1) / unit; count <= 0x7FF; ++count) {
    if (PlaceableAlone(static_cast<uint32_t>(count), shift)) {
      out = count * unit;
      return true;
    }
  }
  return false;
}

void CheckEncoder(const EncodeFn& encode) {
  // The 2047 sizes in 2 KiB steps that shift 3 could write: none may come out as a flag the game maps short, and none may
  // grow when the size it first came to is already mapped in full.
  int unplaceable = 0, grown_needlessly = 0, too_small = 0, failed = 0, not_smallest = 0, coarser_needlessly = 0;
  for (uint32_t size = 2048; size < 4u * 1024 * 1024; size += 2048) {
    uint32_t mantissa = 0, shift = 0;
    if (!encode(size, mantissa, shift, 0)) {
      ++failed;
      continue;
    }
    const uint64_t encoded = uint64_t(mantissa) << (shift + 8);
    if (!PlaceableAlone(mantissa, shift)) ++unplaceable;
    if (encoded < size) ++too_small;
    uint64_t today = 0;
    uint32_t old_m = 0, old_s = 0;
    EncodeLikeToday(size, old_m, old_s, 0);
    today = uint64_t(old_m) << (old_s + 8);
    if (PlaceableAlone(old_m, old_s) && encoded != today) ++grown_needlessly;
    uint64_t smallest = 0;
    if (!SmallestInFull(size, shift, smallest) || smallest != encoded) ++not_smallest;
    // A coarser page class only when no finer one can write the size.
    for (uint32_t finer = 3; finer < shift; ++finer) {
      if (SmallestInFull(size, finer, smallest)) ++coarser_needlessly;
    }
  }
  CHECK(failed == 0);
  CHECK(unplaceable == 0);
  CHECK(too_small == 0);
  CHECK(grown_needlessly == 0);
  CHECK(not_smallest == 0);
  CHECK(coarser_needlessly == 0);

  // Every size a flag can describe, in each page class, and one byte more, whichever class is preferred.
  int unwritable = 0;
  for (uint32_t page = 3; page <= 15; ++page) {
    for (uint32_t count = 1; count <= 0x7FF; count += 7) {
      const uint64_t size = uint64_t(count) << (page + 8);
      if (size + 1 > 0xFFFFFFFFu) continue;  // past what a 32-bit size holds
      for (uint32_t extra = 0; extra < 2; ++extra) {
        uint32_t m = 0, s = 0;
        const uint32_t wanted = static_cast<uint32_t>(size + extra);
        if (!encode(wanted, m, s, page) || !PlaceableAlone(m, s) || (uint64_t(m) << (s + 8)) < wanted) ++unwritable;
      }
    }
  }
  CHECK(unwritable == 0);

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
    if (!PlaceableAlone(mantissa, shift) || (uint64_t(mantissa) << (shift + 8)) < size) ++bad;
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

  // The flag the crash report shows is refused, with the sizes the game would map.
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

  // The chunk table has 128 entries for both segments together: 128 chunks pack, 129 are refused with the count, whichever
  // segment they are in.
  Rsc5Resource full_table = resource_of(FlagOf(2036, 3, 0, 0));
  error.clear();
  CHECK(BuildRsc5File(full_table, file, out_flag, error, require_placeable));
  CHECK(file.size() == 12 + size_t(2036) * 2048);
  Rsc5Resource over_table = resource_of(FlagOf(2037, 3, 0, 0));
  error.clear();
  CHECK(!BuildRsc5File(over_table, file, out_flag, error, require_placeable));
  CHECK(error.find("129 chunks") != std::string::npos);
  Rsc5Resource shared_ok = resource_of(FlagOf(1024, 3, 1024, 3));  // 64 + 64
  error.clear();
  CHECK(BuildRsc5File(shared_ok, file, out_flag, error, require_placeable));
  Rsc5Resource shared_over = resource_of(FlagOf(1024, 3, 1040, 3));  // 64 + 65
  error.clear();
  CHECK(!BuildRsc5File(shared_over, file, out_flag, error, require_placeable));
  CHECK(error.find("129 chunks (virtual 64, physical 65)") != std::string::npos);

  // The switch that lets it through unchanged is only for the mod loader's own switch (model_mods_repair_placement off).
  Rsc5Resource unchecked = resource_of(0x8000101Fu);
  CHECK(BuildRsc5File(unchecked, file, out_flag, error, false));
  Rsc5Resource unchecked_over = resource_of(FlagOf(2037, 3, 0, 0));
  CHECK(BuildRsc5File(unchecked_over, file, out_flag, error, false));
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

  // The other segment already holds 100 of the table's 128 chunks (1600 pages of 2 KiB): what is written for this one
  // fits the 28 that are left, or is refused, in every route that sets a size.
  int crowded = 0, written = 0;
  for (uint32_t shift = 3; shift <= 8; ++shift) {
    for (uint32_t size = 0x1000; size < 0x300000; size += 0x2F000) {
      for (int physical = 0; physical < 2; ++physical) {
        Rsc5Resource resource;
        resource.type = 63;
        const uint32_t other_bytes = 1600u << 11;
        resource.flag = physical ? FlagOf(1600, 3, 0, 0) : FlagOf(0, 0, 1600, 3);
        resource.virtual_size = physical ? other_bytes : size;
        resource.physical_size = physical ? size : other_bytes;
        resource.data.assign(size_t(resource.virtual_size) + resource.physical_size, 1);
        std::string error;
        const bool ok = physical ? SetPhysicalPageShift(resource, shift, error) : SetVirtualPageShift(resource, shift, error);
        if (!ok) continue;
        ++written;
        if (!RulePlaceable(resource.flag)) ++crowded;
      }
    }
  }
  CHECK(written > 20 && crowded == 0);
  for (uint32_t extra = 1; extra < 0x400000; extra += 0x9A3D1) {
    for (int physical = 0; physical < 2; ++physical) {
      Rsc5Resource resource;
      resource.type = 63;
      resource.flag = physical ? FlagOf(1600, 3, 4, 3) : FlagOf(4, 3, 1600, 3);
      resource.virtual_size = physical ? 1600u << 11 : 4u << 11;
      resource.physical_size = physical ? 4u << 11 : 1600u << 11;
      resource.data.assign(size_t(resource.virtual_size) + resource.physical_size, 1);
      std::string error;
      const bool ok = physical ? GrowPhysicalSegment(resource, extra, error) : GrowVirtualSegment(resource, extra, error);
      if (ok) CHECK(RulePlaceable(resource.flag));
    }
  }
}

// ---- the fixup log: the chunk table read the way the game lays it out ----

// The table of a fixup stop (address 0x50007820), word by word as it lay in guest memory: 3 virtual chunks and no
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
  const uint32_t huge[] = {0x00810000, 0x50000000, 0xA0000000, 0x00008000};  // 129 chunks
  const std::vector<uint8_t> too_many = BigEndian(huge, 4);
  const FixupTableReport many = DescribeFixupTable(too_many.data(), too_many.size(), kFaultAddress);
  CHECK(many.readable && !many.counts_fit && many.over_slot && many.chunk_total == 129 && many.entries.size() == 1);
  bool says_over = false;
  for (const std::string& line : FormatFixupTable(many, kFaultAddress)) {
    if (line.find("129 chunks") != std::string::npos && line.find("128 entries") != std::string::npos) says_over = true;
  }
  CHECK(says_over);
  // 126 chunks the slot holds but the bytes do not: short, not over.
  const uint32_t short_words[] = {0x007D0001, 0x50000000, 0xA0000000, 0x00008000};
  const std::vector<uint8_t> short_bytes = BigEndian(short_words, 4);
  const FixupTableReport shorter = DescribeFixupTable(short_bytes.data(), short_bytes.size(), kFaultAddress);
  CHECK(shorter.readable && !shorter.counts_fit && !shorter.over_slot && shorter.chunk_total == 126);

  // The slot holds 128 entries: a table of 128 reads in full, one of 129 is over it (the 128 that are there are read).
  CHECK(kFixupSlotEntries == 128);
  for (uint32_t physical : {28u, 29u}) {
    std::vector<uint32_t> words(1 + 3 * 128, 0);
    words[0] = (100u << 16) | physical;
    for (uint32_t i = 0; i < 128; ++i) {
      words[1 + 3 * i] = (i < 100 ? 0x50000000u : 0x60000000u) + i * 0x1000;
      words[1 + 3 * i + 2] = 0x1000;
    }
    const std::vector<uint8_t> slot = BigEndian(words.data(), words.size());
    const FixupTableReport full = DescribeFixupTable(slot.data(), slot.size(), 0x50000000);
    CHECK(full.entries.size() == 128 && full.chunk_total == 100 + physical && full.holder == 0);
    CHECK(full.counts_fit == (physical == 28) && full.over_slot == (physical == 29));
  }
  const FixupTableReport cut = DescribeFixupTable(table.data(), 4 + 12 * 2 + 5, kFaultAddress);
  CHECK(cut.entries.size() == 2 && !cut.counts_fit);
  CHECK(!DescribeFixupTable(table.data(), 3, kFaultAddress).readable);
  CHECK(!DescribeFixupTable(nullptr, 0, kFaultAddress).readable);
}

// ---- the repair: pad the segments the game maps short, move nothing ----

constexpr uint32_t kRsc5Magic = 0x05435352u;
constexpr uint32_t kMarker = 0x0FF512EFu;

void PutBE32(std::vector<uint8_t>& out, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(value >> shift));
}

uint32_t GetBE32(const std::vector<uint8_t>& bytes, size_t at) { return FixupBe32(&bytes[at]); }

// A resource's segments with a recognisable content: every word of the virtual segment is its own address, and a
// pointer to the 0x7820 byte (the offset that stop was at) sits at offset 0x100.
std::vector<uint8_t> Payload(size_t virtual_bytes, size_t physical_bytes) {
  std::vector<uint8_t> out;
  for (size_t at = 0; at < virtual_bytes; at += 4) PutBE32(out, 0x50000000u + static_cast<uint32_t>(at));
  for (size_t at = 0; at < physical_bytes; at += 4) PutBE32(out, 0x60000000u + static_cast<uint32_t>(at));
  if (virtual_bytes > 0x7820) {
    out[0x100] = 0x50;
    out[0x101] = 0x00;
    out[0x102] = 0x78;
    out[0x103] = 0x20;
  }
  return out;
}

// The file as the archive holds a compressed resource: RSC5 header with the XCompress marker and the stream length,
// then the stream.
std::vector<uint8_t> CompressedFile(uint32_t flag, uint32_t type, const std::vector<uint8_t>& payload) {
  const std::vector<uint8_t> stream = LzxEncodeStored(payload.data(), payload.size());
  std::vector<uint8_t> file;
  PutBE32(file, kRsc5Magic);
  PutBE32(file, type);
  PutBE32(file, flag);
  PutBE32(file, kMarker);
  PutBE32(file, static_cast<uint32_t>(stream.size()));
  file.insert(file.end(), stream.begin(), stream.end());
  return file;
}

// And an uncompressed one: twelve bytes of header, then the segments.
std::vector<uint8_t> UncompressedFile(uint32_t flag, uint32_t type, const std::vector<uint8_t>& payload) {
  std::vector<uint8_t> file;
  PutBE32(file, kRsc5Magic);
  PutBE32(file, type);
  PutBE32(file, flag);
  file.insert(file.end(), payload.begin(), payload.end());
  return file;
}

// The segments of a repaired file, whichever shape it came back in.
bool Segments(const std::vector<uint8_t>& file, uint32_t flag, std::vector<uint8_t>& out) {
  const uint64_t total = PlaceVirtualSegment(flag).declared + PlacePhysicalSegment(flag).declared;
  if (file.size() < 12 || GetBE32(file, 0) != kRsc5Magic || GetBE32(file, 8) != flag) return false;
  if (flag & 0x40000000u) {
    if (file.size() <= 20 || GetBE32(file, 12) != kMarker || GetBE32(file, 16) != file.size() - 20) return false;
    return LzxDecompress(file.data() + 20, file.size() - 20, out, static_cast<size_t>(total));
  }
  if (file.size() != 12 + total) return false;
  out.assign(file.begin() + 12, file.end());
  return true;
}

using RepairFn = std::function<PlacementRepair(std::vector<uint8_t>&, uint32_t&, uint32_t, std::string&)>;

// Planted defect: the data is padded but the flag keeps declaring the old size.
PlacementRepair RepairKeepsFlag(std::vector<uint8_t>& file, uint32_t& flag, uint32_t type, std::string& error) {
  const uint32_t old_flag = flag;
  const PlacementRepair result = RepairResourcePlacement(file, flag, type, error);
  flag = old_flag;
  return result;
}

// Planted defect: the zeros go in front of the virtual segment, so every virtual pointer is off by the padding.
PlacementRepair RepairPadsFront(std::vector<uint8_t>& file, uint32_t& flag, uint32_t type, std::string& error) {
  const SegmentPlacement v = PlaceVirtualSegment(flag);
  uint32_t mantissa = 0, shift = 0;
  Rsc5Resource resource;
  resource.type = type;
  resource.flag = flag;
  resource.virtual_size = static_cast<uint32_t>(v.declared);
  resource.physical_size = static_cast<uint32_t>(PlacePhysicalSegment(flag).declared);
  // Only a compressed file with a short virtual segment is padded wrongly; the rest is the real repair.
  if (!(flag & 0x40000000u) || file.size() <= 20 || v.complete() ||
      !LzxDecompress(file.data() + 20, file.size() - 20, resource.data,
                     size_t(resource.virtual_size) + resource.physical_size) ||
      !SmallestPlaceableEncoding(v.declared, v.shift, mantissa, shift)) {
    return RepairResourcePlacement(file, flag, type, error);
  }
  const uint32_t padded = static_cast<uint32_t>(SegmentBytes(mantissa, shift));
  resource.data.insert(resource.data.begin(), padded - resource.virtual_size, 0);
  resource.virtual_size = padded;
  resource.flag = (flag & ~0x7FFFu) | (shift << 11) | mantissa;
  std::vector<uint8_t> packed;
  uint32_t packed_flag = 0;
  if (!BuildRsc5File(resource, packed, packed_flag, error)) return PlacementRepair::kRefused;
  file = packed;
  flag = packed_flag;
  return PlacementRepair::kRepaired;
}

void CheckRepair(const RepairFn& repair) {
  // The logged case: a compressed resource of 0x7C00 virtual bytes, a pointer at 0x7820. It comes back at 0x8000
  // bytes (flag 0xc0001020), the old bytes first and zeros after, nothing moved.
  do {
    const uint32_t original = 0xC000101Fu;
    const std::vector<uint8_t> payload = Payload(0x7C00, 0);
    std::vector<uint8_t> file = CompressedFile(original, 63, payload);
    uint32_t flag = original;
    std::string error;
    CHECK(repair(file, flag, 63, error) == PlacementRepair::kRepaired);
    CHECK(flag == 0xC0001020u);
    CHECK(FlagPlaceable(flag));
    std::vector<uint8_t> segments;
    REQUIRE(Segments(file, flag, segments));
    REQUIRE(segments.size() == 0x8000);
    CHECK(std::equal(payload.begin(), payload.end(), segments.begin()));
    CHECK(std::all_of(segments.begin() + 0x7C00, segments.end(), [](uint8_t b) { return b == 0; }));
    CHECK(segments.size() > 0x7820 && GetBE32(segments, 0x100) == 0x50007820u);  // the pointer is where it was ...
    CHECK(PlaceVirtualSegment(flag).mapped > 0x7820);                           // ... and its target is mapped
    CHECK(GetBE32(file, 4) == 63);
  } while (false);

  // Both segments short, compressed, past one LZX frame: it comes back in the shape the packer picks for that size
  // (uncompressed, twelve bytes of header), with each segment padded at its own end.
  do {
    const uint32_t original = 0xC0000000u | (2u << 26) | (31u << 15) | (2u << 11) | 31u;  // 0x7C00 + 0x7C00
    const std::vector<uint8_t> payload = Payload(0x7C00, 0x7C00);
    std::vector<uint8_t> file = CompressedFile(original, 63, payload);
    uint32_t flag = original;
    std::string error;
    CHECK(repair(file, flag, 63, error) == PlacementRepair::kRepaired);
    CHECK(FlagPlaceable(flag) && PlaceVirtualSegment(flag).declared == 0x8000 &&
          PlacePhysicalSegment(flag).declared == 0x8000);
    CHECK((flag & 0xC0000000u) == 0x80000000u && file.size() == 12 + 0x10000);
    std::vector<uint8_t> segments;
    REQUIRE(Segments(file, flag, segments));
    REQUIRE(segments.size() == 0x10000);
    CHECK(std::equal(payload.begin(), payload.begin() + 0x7C00, segments.begin()));
    CHECK(std::equal(payload.begin() + 0x7C00, payload.end(), segments.begin() + 0x8000));
    CHECK(std::all_of(segments.begin() + 0x7C00, segments.begin() + 0x8000, [](uint8_t b) { return b == 0; }));
    CHECK(std::all_of(segments.begin() + 0x8000 + 0x7C00, segments.end(), [](uint8_t b) { return b == 0; }));
  } while (false);

  // Only the physical segment short, the file uncompressed already.
  do {
    const uint32_t original = 0x80000000u | (2u << 26) | (31u << 15) | (2u << 11) | 32u;  // 0x8000 + 0x7C00
    const std::vector<uint8_t> payload = Payload(0x8000, 0x7C00);
    std::vector<uint8_t> file = UncompressedFile(original, 6, payload);
    uint32_t flag = original;
    std::string error;
    CHECK(repair(file, flag, 6, error) == PlacementRepair::kRepaired);
    CHECK(FlagPlaceable(flag) && PlaceVirtualSegment(flag).declared == 0x8000 &&
          PlacePhysicalSegment(flag).declared == 0x8000);
    CHECK((flag & 0x7FFu) == 32u && ((flag >> 11) & 0xFu) == 2u);  // the virtual field is untouched
    std::vector<uint8_t> segments;
    REQUIRE(Segments(file, flag, segments) && segments.size() == 0x10000);
    CHECK(std::equal(payload.begin(), payload.end(), segments.begin()));
    CHECK(GetBE32(file, 4) == 6);
  } while (false);

  // Sizes the game already maps in full go through untouched, and so does anything that is not a resource.
  {
    const std::vector<uint8_t> payload = Payload(0x8000, 0);
    std::vector<uint8_t> file = CompressedFile(0xC0001810u, 63, payload);
    const std::vector<uint8_t> before = file;
    uint32_t flag = 0xC0001810u;
    std::string error;
    CHECK(repair(file, flag, 63, error) == PlacementRepair::kUnchanged && file == before && flag == 0xC0001810u);
    std::vector<uint8_t> plain = {1, 2, 3};
    flag = 3;
    CHECK(repair(plain, flag, 0, error) == PlacementRepair::kUnchanged && flag == 3 && plain.size() == 3);
  }

  // What cannot be repaired is refused and left as it was: a stream that does not decode to the sizes of the flag, a
  // file cut short, an uncompressed file of the wrong length, a header that is not RSC5.
  {
    const std::vector<uint8_t> payload = Payload(0x7C00, 0);
    const std::vector<uint8_t> good = CompressedFile(0xC000101Fu, 63, payload);
    std::string error;
    const auto refused = [&](std::vector<uint8_t> file, uint32_t flag) {
      const std::vector<uint8_t> before = file;
      const uint32_t flag_before = flag;
      error.clear();
      return repair(file, flag, 63, error) == PlacementRepair::kRefused && file == before && flag == flag_before &&
             !error.empty();
    };
    CHECK(refused(CompressedFile(0xC000101Fu, 63, Payload(0x4000, 0)), 0xC000101Fu));
    std::vector<uint8_t> cut = good;
    cut.resize(cut.size() / 2);
    CHECK(refused(cut, 0xC000101Fu));
    std::vector<uint8_t> no_length = good;
    no_length[16] = no_length[17] = no_length[18] = no_length[19] = 0;
    CHECK(refused(no_length, 0xC000101Fu));
    std::vector<uint8_t> not_rsc5 = good;
    not_rsc5[0] = 'X';
    CHECK(refused(not_rsc5, 0xC000101Fu));
    CHECK(refused(UncompressedFile(0x8000101Fu, 63, Payload(0x7000, 0)), 0x8000101Fu));  // twelve bytes + 0x7C00 wanted
  }
}

// PadToPlaceable on its own, and the resource gate of the writer.
void CheckPadAndGate() {
  Rsc5Resource resource;
  resource.type = 63;
  resource.flag = 0x8000101Fu;
  resource.virtual_size = 0x7C00;
  resource.data = Payload(0x7C00, 0);
  std::string error;
  CHECK(PadToPlaceable(resource, error));
  CHECK(resource.virtual_size == 0x8000 && resource.flag == 0x80001020u && resource.data.size() == 0x8000);
  CHECK(PadToPlaceable(resource, error) && resource.flag == 0x80001020u);  // already mapped in full: no change
  Rsc5Resource disagree = resource;
  disagree.virtual_size = 0x7000;
  CHECK(!PadToPlaceable(disagree, error) && !error.empty());

  // The gate sees every resource the writer is given and no plain file; it may change what is kept or leave it out.
  Rpf3Writer writer;
  std::vector<std::string> seen;
  writer.SetResourceGate([&](const std::string& path, std::vector<uint8_t>& data, uint32_t& flag, uint32_t type) {
    seen.push_back(path);
    if (path.find("refuse") != std::string::npos) return false;
    if (path.find("pad") != std::string::npos) {
      data.push_back(9);
      flag |= 0x1;
    }
    (void)type;
    return true;
  });
  std::vector<Rpf3Step> journal;
  writer.SetJournal(&journal);

  const uint32_t resource_flag = 0x80000000u | 0x40u;
  CHECK(writer.Add("a/plain.bin", {1, 2, 3}, 3, 0).added);
  CHECK(seen.empty());  // a plain file does not reach the gate
  const Rpf3Added padded = writer.Add("a/pad.xrsc", {1, 2}, resource_flag, 63);
  CHECK(padded && padded.flag == (resource_flag | 1) && padded.size == 3);
  CHECK(!writer.Add("a/refuse.xrsc", {1}, resource_flag, 63) && writer.size() == 2);
  const Rpf3Added hashed = writer.AddHashed("a/pad_h.xrsc", 0x1234, {7}, resource_flag, 63);
  CHECK(hashed && hashed.size == 2);
  CHECK(!writer.AddHashed("a/refuse_h.xrsc", 0x1235, {7}, resource_flag, 63) && writer.size() == 3);
  CHECK(writer.Replace("a/pad.xrsc", {5}, resource_flag));                   // the gate pads it again
  std::vector<uint8_t> kept;
  CHECK(writer.Read("a/pad.xrsc", kept) && kept == (std::vector<uint8_t>{5, 9}));
  // A refusing gate keeps the old payload on a Replace.
  Rpf3Writer other;
  other.Add("b/keep.xrsc", {1}, resource_flag, 63);
  other.SetResourceGate([](const std::string&, std::vector<uint8_t>&, uint32_t&, uint32_t) { return false; });
  CHECK(!other.Replace("b/keep.xrsc", {2}, resource_flag));
  CHECK(other.Read("b/keep.xrsc", kept) && kept == (std::vector<uint8_t>{1}));

  // The journal keeps what the gate made of each entry, so a replay does not need the gate again.
  size_t adds = 0;
  for (const Rpf3Step& step : journal) {
    if (step.kind == Rpf3Step::Kind::kAdd && step.path == "a/pad.xrsc") {
      CHECK(step.data == (std::vector<uint8_t>{1, 2, 9}) && step.flag == (resource_flag | 1));
      ++adds;
    }
  }
  CHECK(adds == 1);

  Rpf3Writer origins;
  origins.SetOrigin("first");
  origins.Add("a/one", {1}, 1, 0);
  origins.SetOrigin("shadowed");
  origins.Add("A/ONE", {2}, 1, 0);
  origins.SetOrigin("late");
  origins.AddHashed("a/two", 3, {3}, 1, 0);
  origins.AddFromFile("a/three", "invented.bin", 1, 1, 0);
  origins.SetOrigin("amended");
  CHECK(origins.Replace("a/one", {4}, 1));
  CHECK(origins.Origins() == (std::vector<std::string>{"first", "shadowed", "amended", "late", "late"}));
  origins.DropRepeats();
  CHECK(origins.Origins() == (std::vector<std::string>{"first", "late", "late"}));
  CHECK(origins.Replace("a/one", {5}, 1));
  CHECK(origins.Origins() == (std::vector<std::string>{"first", "amended", "late", "late"}));

  Rpf3Writer refused;
  refused.SetResourceGate([](const std::string&, std::vector<uint8_t>&, uint32_t&, uint32_t) { return false; });
  refused.SetOrigin("rejected");
  CHECK(!refused.Add("a/bad", {1}, 0x80000000u, 0));
  CHECK(refused.Origins().empty());
}

// ---- the chunk table holds 128 entries, for both segments together ----

// What the budget checks put to the test: the rule that says whether a flag is placeable, the encoder for one segment's
// size, and the repair of a whole resource.
struct BudgetRules {
  std::function<bool(uint32_t flag)> placeable;
  EncodeFn encode;
  std::function<bool(Rsc5Resource&, std::string&)> pad;
};

// Planted defect for the rule: a flag is placeable when both segments are mapped in full, however many chunks that takes.
bool PlaceableNoCount(uint32_t flag) { return PlaceVirtualSegment(flag).complete() && PlacePhysicalSegment(flag).complete(); }

// Planted defect for the repair: each segment to the smallest size the game maps in full, in its own page class or a
// coarser one, with no limit on the chunks.
bool PadWithoutCount(Rsc5Resource& resource, std::string& error) {
  const uint32_t flag = resource.flag;
  const SegmentPlacement v = PlaceVirtualSegment(flag);
  const SegmentPlacement p = PlacePhysicalSegment(flag);
  if (v.declared != resource.virtual_size || p.declared != resource.physical_size) {
    error = "the flag and the segment sizes do not agree";
    return false;
  }
  uint32_t vm = v.mantissa, vs = v.shift, pm = p.mantissa, ps = p.shift;
  if (v.declared != 0 && !SmallestPlaceableEncoding(v.declared, v.shift, vm, vs, 0xFFFFFFFFu)) return false;
  if (p.declared != 0 && !SmallestPlaceableEncoding(p.declared, p.shift, pm, ps, 0xFFFFFFFFu)) return false;
  const uint32_t virtual_size = static_cast<uint32_t>(SegmentBytes(vm, vs));
  const uint32_t physical_size = static_cast<uint32_t>(SegmentBytes(pm, ps));
  resource.data.insert(resource.data.begin() + resource.virtual_size, virtual_size - resource.virtual_size, 0);
  resource.data.resize(size_t(virtual_size) + physical_size, 0);
  resource.virtual_size = virtual_size;
  resource.physical_size = physical_size;
  resource.flag = (flag & 0xC0000000u) | (ps << 26) | (pm << 15) | (vs << 11) | vm;
  return true;
}

// `after` is `before` padded: each segment starts where it did, holds the old bytes first and zeros after.
bool PaddedLikeThis(const Rsc5Resource& before, const Rsc5Resource& after) {
  const uint64_t v = PlaceVirtualSegment(after.flag).declared;
  const uint64_t p = PlacePhysicalSegment(after.flag).declared;
  if (after.virtual_size != v || after.physical_size != p || after.data.size() != v + p) return false;
  if (v < before.virtual_size || p < before.physical_size) return false;
  const auto zeros = [](std::vector<uint8_t>::const_iterator from, std::vector<uint8_t>::const_iterator to) {
    return std::all_of(from, to, [](uint8_t b) { return b == 0; });
  };
  return std::equal(before.data.begin(), before.data.begin() + before.virtual_size, after.data.begin()) &&
         zeros(after.data.begin() + before.virtual_size, after.data.begin() + v) &&
         std::equal(before.data.begin() + before.virtual_size, before.data.end(), after.data.begin() + v) &&
         zeros(after.data.begin() + v + before.physical_size, after.data.end());
}

Rsc5Resource ResourceOf(uint32_t flag) {
  Rsc5Resource resource;
  resource.type = 63;
  resource.flag = flag;
  resource.virtual_size = static_cast<uint32_t>(PlaceVirtualSegment(flag).declared);
  resource.physical_size = static_cast<uint32_t>(PlacePhysicalSegment(flag).declared);
  resource.data = Payload(resource.virtual_size, resource.physical_size);
  return resource;
}

void CheckChunkBudget(const BudgetRules& rules) {
  // One segment alone, at the edge of the table: 127 chunks of 32 KiB and one of 8 KiB are 128, and a page of 2 KiB more
  // is 129 chunks, every one of them mapped.
  CHECK(RuleChunks(2036, 3) == 128 && RuleMapsInFull(2036, 3));
  CHECK(rules.placeable(FlagOf(2036, 3, 0, 0)) && rules.placeable(FlagOf(0, 0, 2036, 3)));
  CHECK(RuleChunks(2037, 3) == 129 && RuleMapsInFull(2037, 3));
  CHECK(!rules.placeable(FlagOf(2037, 3, 0, 0)) && !rules.placeable(FlagOf(0, 0, 2037, 3)));
  // 131 chunks, the most one segment can take: 2047 pages of 4 KiB are 127 chunks of 64 KiB and four smaller ones.
  CHECK(RuleChunks(0x7FF, 4) == 131 && RuleMapsInFull(0x7FF, 4));
  CHECK(!rules.placeable(FlagOf(0x7FF, 4, 0, 0)) && !rules.placeable(FlagOf(0, 0, 0x7FF, 4)));

  // The two segments share the table: each is fine alone and together they are 128 chunks, or 129.
  CHECK(RuleChunks(1024, 3) == 64 && RuleChunks(1040, 3) == 65 && RuleChunks(2032, 3) == 127);
  CHECK(rules.placeable(FlagOf(1024, 3, 0, 0)) && rules.placeable(FlagOf(0, 0, 1040, 3)));
  CHECK(rules.placeable(FlagOf(1024, 3, 1024, 3)));   // 64 + 64
  CHECK(!rules.placeable(FlagOf(1024, 3, 1040, 3)));  // 64 + 65
  CHECK(!rules.placeable(FlagOf(1040, 3, 1024, 3)));
  CHECK(rules.placeable(FlagOf(2032, 3, 16, 3)));     // 127 + 1
  CHECK(!rules.placeable(FlagOf(2032, 3, 32, 3)));    // 127 + 2
  CHECK(!rules.placeable(FlagOf(2036, 3, 16, 3)));    // 128 + 1

  // Flags made of segments the game maps in full (so only the count tells them apart), from any page class: the rule
  // under test and the one stated here agree, and many of them are over the table.
  std::vector<uint32_t> in_full[16];
  for (uint32_t shift = 0; shift <= 15; ++shift) {
    for (uint32_t mantissa = 0; mantissa <= 0x7FF; ++mantissa) {
      if (RuleMapsInFull(mantissa, shift)) in_full[shift].push_back(mantissa);
    }
  }
  uint32_t seed = 777;
  int differ = 0, over_table = 0;
  const auto next = [&seed]() {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
  };
  for (int i = 0; i < 100000; ++i) {
    const uint32_t vs = next() % 16, ps = next() % 16;
    const uint32_t vm = in_full[vs][next() % in_full[vs].size()];
    const uint32_t pm = in_full[ps][next() % in_full[ps].size()];
    const uint32_t flag = FlagOf(vm, vs, pm, ps);
    if (rules.placeable(flag) != RulePlaceable(flag)) ++differ;
    if (!RulePlaceable(flag)) ++over_table;
  }
  CHECK(differ == 0);
  CHECK(over_table > 5000);  // the sweep does reach flags the table cannot hold

  // The encoder steps to a coarser page class when the one asked for would take more chunks than the table has.
  uint32_t mantissa = 0, shift = 0;
  CHECK(rules.encode(0x7FF000, mantissa, shift, 4) && shift == 5 && mantissa == 1024);  // 131 chunks at 4, 64 at 5
  CHECK(rules.encode(2037u * 2048u, mantissa, shift, 3) && shift == 3 && mantissa == 2040);  // 2037, 2038: 129 chunks

  // A segment that may take only part of the table (the other one holds the rest) is sized within what is left, or
  // refused when no page class can.
  int over_room = 0, wrong_answer = 0;
  for (uint32_t room : {1u, 3u, 20u, 64u}) {
    for (uint32_t size = 0x800; size < 0x3000000; size += size / 5 + 0x1801) {
      uint32_t m = 0, s = 0;
      const bool ok = EncodeSegmentSize(size, m, s, 0, room);
      bool possible = false;
      for (uint32_t page = 3; page <= 15 && !possible; ++page) {
        const uint64_t unit = uint64_t(256) << page;
        for (uint64_t count = (size + unit - 1) / unit; count <= 0x7FF; ++count) {
          if (RuleMapsInFull(static_cast<uint32_t>(count), page) && RuleChunks(static_cast<uint32_t>(count), page) <= room) {
            possible = true;
            break;
          }
        }
      }
      if (ok && (!RuleMapsInFull(m, s) || RuleChunks(m, s) > room || (uint64_t(m) << (s + 8)) < size)) ++over_room;
      if (ok != possible) ++wrong_answer;
    }
  }
  CHECK(over_room == 0 && wrong_answer == 0);

  // PadToPlaceable: a resource whose segments the game maps in full, with chunks past the table together, is written in
  // a coarser page class (the same bytes), and one whose chunks fit is left alone.
  {
    const Rsc5Resource before = ResourceOf(FlagOf(2036, 3, 16, 3));  // 128 + 1
    Rsc5Resource after = before;
    std::string error;
    CHECK(rules.pad(after, error));
    CHECK(RulePlaceable(after.flag) && PaddedLikeThis(before, after));
    CHECK(PlaceVirtualSegment(after.flag).shift == 4 && PlacePhysicalSegment(after.flag).shift == 3);
    CHECK(after.virtual_size == before.virtual_size && after.physical_size == before.physical_size);  // nothing added
  }
  {
    const Rsc5Resource before = ResourceOf(FlagOf(1600, 3, 1600, 3));  // 100 + 100
    Rsc5Resource after = before;
    std::string error;
    CHECK(rules.pad(after, error));
    CHECK(RulePlaceable(after.flag) && PaddedLikeThis(before, after));
    CHECK(after.data.size() == before.data.size());
  }
  {
    const Rsc5Resource before = ResourceOf(FlagOf(2037, 3, 0, 0));  // one segment, 129 chunks
    Rsc5Resource after = before;
    std::string error;
    CHECK(rules.pad(after, error));
    CHECK(RulePlaceable(after.flag) && PaddedLikeThis(before, after));
  }
  {
    const Rsc5Resource before = ResourceOf(FlagOf(1024, 3, 1024, 3));  // 64 + 64: fits as it is
    Rsc5Resource after = before;
    std::string error;
    CHECK(rules.pad(after, error));
    CHECK(after.flag == before.flag && after.data == before.data);
  }
}

// What a segment of 2047 pages of 1 KiB (the largest count in the page class of shift 2: 2,096,128 bytes) comes back as:
// the class has no larger count that the game maps in full, so it is written in the next one, 1024 pages of 2 KiB.
void CheckCoarserPageClass() {
  const uint32_t flag = FlagOf(2047, 2, 0, 0);
  CHECK(!FlagPlaceable(flag) && PlaceVirtualSegment(flag).declared == 2096128);
  const Rsc5Resource before = ResourceOf(flag);
  Rsc5Resource after = before;
  std::string error;
  CHECK(PadToPlaceable(after, error));
  CHECK(after.flag == FlagOf(1024, 3, 0, 0) && after.virtual_size == 2097152 && PaddedLikeThis(before, after));

  // The same through a file in the shape the archive holds it.
  std::vector<uint8_t> file = UncompressedFile(flag, 63, before.data);
  uint32_t file_flag = flag;
  CHECK(RepairResourcePlacement(file, file_flag, 63, error) == PlacementRepair::kRepaired);
  CHECK(file_flag == FlagOf(1024, 3, 0, 0) && file.size() == 12 + 2097152);
  std::vector<uint8_t> segments;
  CHECK(Segments(file, file_flag, segments) && segments.size() >= before.data.size() &&
        std::equal(before.data.begin(), before.data.end(), segments.begin()));
}

// A file in either shape is read the same way (the vehicle pass of the mod loader reads one), and a file that is neither
// is said so.
void CheckReadFile() {
  const Rsc5Resource small = ResourceOf(FlagOf(16, 3, 0, 0) | 0x40000000u);  // 32 KiB, one LZX frame
  const Rsc5Resource large = ResourceOf(FlagOf(34, 3, 0, 0));                 // 0x11000 bytes: more than a frame
  const struct {
    const Rsc5Resource& resource;
    std::vector<uint8_t> file;
  } cases[] = {{small, CompressedFile(small.flag, 63, small.data)}, {large, UncompressedFile(large.flag, 63, large.data)}};
  for (const auto& c : cases) {
    std::string error;
    Rsc5Resource read;
    CHECK(CheckRsc5File(c.file, error));
    CHECK(ReadRsc5File(c.file, read, error));
    CHECK(read.type == 63 && read.flag == c.resource.flag && read.virtual_size == c.resource.virtual_size &&
          read.physical_size == c.resource.physical_size && read.data == c.resource.data);
  }

  std::string error;
  Rsc5Resource read;
  std::vector<uint8_t> cut = cases[1].file;
  cut.pop_back();
  CHECK(!CheckRsc5File(cut, error) && !error.empty());  // a byte short of what the flag declares
  cut = cases[1].file;
  cut.push_back(0);
  CHECK(!ReadRsc5File(cut, read, error));
  std::vector<uint8_t> not_rsc5 = cases[1].file;
  not_rsc5[0] = 'X';
  CHECK(!CheckRsc5File(not_rsc5, error) && !ReadRsc5File(not_rsc5, read, error));
  CHECK(!CheckRsc5File({1, 2, 3}, error));
  std::vector<uint8_t> broken = cases[0].file;
  broken.resize(broken.size() / 2);
  CHECK(!ReadRsc5File(broken, read, error));
}

// ---- the mod loader's use of the repair: the writer's gate, and the bare-segment path ----

using GateMaker = std::function<Rpf3ResourceGate(bool repair, bool load_refused, PlacementReport report)>;

// Planted defect: a gate that lets a resource it could not repair through whatever the setting says.
Rpf3ResourceGate ForgetfulGate(bool repair, bool, PlacementReport report) {
  return MakePlacementGate(repair, true, std::move(report));
}

// A report the gate was given, or an empty one when it was not given that many.
const PlacementOutcome& ReportAt(const std::vector<PlacementOutcome>& reports, size_t index) {
  static const PlacementOutcome none{PlacementVerdict::kFine, 0, "", ""};
  return index < reports.size() ? reports[index] : none;
}

void CheckGate(const GateMaker& make_gate) {
  struct Case {
    const char* path;
    uint32_t flag;
    std::vector<uint8_t> file;
  };
  const uint32_t over_table = FlagOf(2036, 3, 16, 3);  // 129 chunks of 128
  const Rsc5Resource over = ResourceOf(over_table);
  const std::vector<Case> cases = {
      {"a/fine.xrsc", 0xC0001810u, CompressedFile(0xC0001810u, 63, Payload(0x8000, 0))},
      {"a/short.xrsc", 0xC000101Fu, CompressedFile(0xC000101Fu, 63, Payload(0x7C00, 0))},
      {"a/crowded.xrsc", over_table, UncompressedFile(over_table, 63, over.data)},
      {"a/broken.xrsc", 0xC000101Fu, CompressedFile(0xC000101Fu, 63, Payload(0x4000, 0))},
  };

  struct Result {
    std::vector<Rpf3Added> added;
    std::vector<PlacementOutcome> reports;
    size_t entries = 0;
  };
  const auto run = [&](bool repair, bool load_refused) {
    Result result;
    Rpf3Writer writer;
    writer.SetResourceGate(make_gate(repair, load_refused, [&](const PlacementOutcome& outcome, const std::string&, uint32_t) {
      result.reports.push_back(outcome);
    }));
    for (const Case& c : cases) result.added.push_back(writer.Add(c.path, c.file, c.flag, 63));
    result.entries = writer.size();
    return result;
  };

  // Repair on, load_refused off: the fine one as it is, the two that can be padded padded, the broken one left out.
  {
    const Result r = run(true, false);
    CHECK(r.added[0] && r.added[0].flag == 0xC0001810u && r.added[0].size == cases[0].file.size());
    CHECK(r.added[1] && r.added[1].flag == 0xC0001020u && r.added[1].size == 32806);
    CHECK(r.added[2] && RulePlaceable(r.added[2].flag) && r.added[2].flag != over_table);
    CHECK(!r.added[3] && r.entries == 3);
    CHECK(r.reports.size() == 3);
    const PlacementOutcome& short_one = ReportAt(r.reports, 0);
    const PlacementOutcome& crowded = ReportAt(r.reports, 1);
    const PlacementOutcome& broken = ReportAt(r.reports, 2);
    CHECK(short_one.verdict == PlacementVerdict::kRepaired && short_one.old_flag == 0xC000101Fu &&
          !short_one.problem.empty());
    CHECK(crowded.verdict == PlacementVerdict::kRepaired && crowded.old_flag == over_table &&
          crowded.problem.find("129 chunks") != std::string::npos);
    CHECK(broken.verdict == PlacementVerdict::kLeftOut && !broken.reason.empty() && broken.old_flag == 0xC000101Fu);
  }
  // load_refused on: the broken one goes in as it is, and says so.
  {
    const Result r = run(true, true);
    CHECK(r.added[3] && r.added[3].flag == 0xC000101Fu && r.added[3].size == cases[3].file.size());
    CHECK(r.entries == 4);
    CHECK(r.reports.size() == 3);
    CHECK(ReportAt(r.reports, 2).verdict == PlacementVerdict::kLetThrough);
    CHECK(r.added[1].flag == 0xC0001020u);  // the others are padded all the same
  }
  // Repair off: nothing is looked at, nothing is changed, nobody is told.
  {
    const Result r = run(false, false);
    CHECK(r.entries == 4 && r.reports.empty());
    for (size_t i = 0; i < cases.size(); ++i) {
      CHECK(r.added[i] && r.added[i].flag == cases[i].flag && r.added[i].size == cases[i].file.size());
    }
  }

  // Replace and AddHashed go through the same gate.
  {
    Rpf3Writer writer;
    writer.SetResourceGate(make_gate(true, false, nullptr));
    writer.Add("a/old.xrsc", cases[0].file, cases[0].flag, 63);
    CHECK(writer.Replace("a/old.xrsc", cases[1].file, cases[1].flag));
    std::vector<uint8_t> kept;
    CHECK(writer.Read("a/old.xrsc", kept) && kept.size() == 32806);
    CHECK(!writer.Replace("a/old.xrsc", cases[3].file, cases[3].flag));
    CHECK(writer.Read("a/old.xrsc", kept) && kept.size() == 32806);  // the refused replacement left the old one
    const Rpf3Added hashed = writer.AddHashed("a/h.xrsc", 0x1234, cases[1].file, cases[1].flag, 63);
    CHECK(hashed && hashed.flag == 0xC0001020u);
    CHECK(!writer.AddHashed("a/h2.xrsc", 0x1235, cases[3].file, cases[3].flag, 63));
  }
}

void CheckBareResource() {
  const auto bare = [](uint32_t flag, uint32_t virtual_size) {
    Rsc5Resource resource = ResourceOf(flag);
    resource.virtual_size = virtual_size;  // a size the flag does not declare, when a case wants one
    return resource;
  };
  // Padded.
  {
    Rsc5Resource resource = ResourceOf(0x8000101Fu);
    const Rsc5Resource before = resource;
    const PlacementOutcome outcome = VetBareResource(resource, true, false);
    CHECK(outcome.verdict == PlacementVerdict::kRepaired && outcome.old_flag == 0x8000101Fu);
    CHECK(resource.flag == 0x80001020u && PaddedLikeThis(before, resource));
  }
  // Fine as it is, and repair off: untouched.
  {
    Rsc5Resource resource = ResourceOf(0x80001810u);
    const Rsc5Resource before = resource;
    CHECK(VetBareResource(resource, true, false).verdict == PlacementVerdict::kFine);
    CHECK(resource.flag == before.flag && resource.data == before.data);
    resource = ResourceOf(0x8000101Fu);
    const Rsc5Resource short_one = resource;
    CHECK(VetBareResource(resource, false, false).verdict == PlacementVerdict::kFine);
    CHECK(resource.flag == short_one.flag && resource.data == short_one.data);
  }
  // Cannot be padded (the sizes disagree with the flag): left out, or let through when load_refused is on.
  {
    Rsc5Resource resource = bare(0x8000101Fu, 0x7000);
    const Rsc5Resource before = resource;
    PlacementOutcome outcome = VetBareResource(resource, true, false);
    CHECK(outcome.verdict == PlacementVerdict::kLeftOut && !outcome.reason.empty());
    CHECK(resource.flag == before.flag && resource.data == before.data && resource.virtual_size == before.virtual_size);
    outcome = VetBareResource(resource, true, true);
    CHECK(outcome.verdict == PlacementVerdict::kLetThrough && resource.flag == before.flag && resource.data == before.data);
  }
}

}  // namespace

int main(int argc, char** argv) {
  mc::modloader::UseTestArchiveKey();
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash must not eat the lines before it
  std::string plant;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--plant") == 0 && i + 1 < argc) plant = argv[++i];
  }

  const EncodeFn real_encode = [](uint32_t size, uint32_t& m, uint32_t& s, uint32_t preferred) {
    return EncodeSegmentSize(size, m, s, preferred);
  };
  const auto real_pad = [](Rsc5Resource& resource, std::string& error) { return PadToPlaceable(resource, error); };
  const GateMaker real_gate = [](bool repair, bool load_refused, PlacementReport report) {
    return MakePlacementGate(repair, load_refused, std::move(report));
  };
  const BudgetRules real_rules{FlagPlaceable, real_encode, real_pad};

  // Each planted defect, as the run that has to fail.
  const struct {
    const char* name;
    std::function<void()> run;
  } planted[] = {
      {"chunk-per-bit", [] { CheckPlacement(PlaceChunkPerBit); }},
      {"old-encoder", [] { CheckEncoder(EncodeLikeToday); }},
      {"old-build", [] { CheckBuild(false); }},
      {"old-logger", [] { CheckLogger(ReadFromZero); }},
      {"repair-flag", [] { CheckRepair(RepairKeepsFlag); }},
      {"repair-front", [] { CheckRepair(RepairPadsFront); }},
      {"no-count-rule",
       [&] {
         BudgetRules rules = real_rules;
         rules.placeable = PlaceableNoCount;
         CheckChunkBudget(rules);
       }},
      {"no-count-encoder",
       [&] {
         BudgetRules rules = real_rules;
         rules.encode = EncodeWithoutCount;
         CheckChunkBudget(rules);
         CheckEncoder(EncodeWithoutCount);
       }},
      {"no-count-repair",
       [&] {
         BudgetRules rules = real_rules;
         rules.pad = PadWithoutCount;
         CheckChunkBudget(rules);
       }},
      {"gate-forgets", [&] { CheckGate(ForgetfulGate); }},
  };

  if (!plant.empty()) {
    bool known = false;
    for (const auto& defect : planted) {
      if (plant == defect.name) {
        defect.run();
        known = true;
      }
    }
    if (!known) {
      std::printf("unknown planted defect '%s'\n", plant.c_str());
      return 2;
    }
  } else {
    CheckPlacement([](uint32_t m, uint32_t s) { return PlaceSegment(m, s); });
    CheckEncoder(real_encode);
    CheckBuild(true);
    CheckSegmentRoutes();
    CheckLogger(ReadRight);
    CheckLoggerReport();
    CheckRepair([](std::vector<uint8_t>& file, uint32_t& flag, uint32_t type, std::string& error) {
      return RepairResourcePlacement(file, flag, type, error);
    });
    CheckPadAndGate();
    CheckChunkBudget(real_rules);
    CheckCoarserPageClass();
    CheckReadFile();
    CheckGate(real_gate);
    CheckBareResource();

    // The old encoder writes 512 of those 2047 sizes as a flag the game maps short (each flag counted by the rule above,
    // not by the code under test); the planted defects have to be told apart from the real thing.
    {
      int short_today = 0;
      for (uint32_t size = 2048; size < 4u * 1024 * 1024; size += 2048) {
        uint32_t m = 0, s = 0;
        EncodeLikeToday(size, m, s, 0);
        if (!RuleMapsInFull(m, s)) ++short_today;
      }
      CHECK(short_today == 512);
    }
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
