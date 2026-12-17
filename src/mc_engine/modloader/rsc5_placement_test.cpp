// A check of what the game maps of a resource flag (rsc5_placement.h), with no game. Build:
//   cmake --build <build dir> --target larecomp_rsc5_placement_test, then run it; exit 0 = passed.
// `--plant <name>` runs the same checks on a deliberately wrong version of the rule under test and must exit 1:
//   chunk-per-bit   the chunk count adds one chunk for every set bit below 8192 instead of one for the whole remainder
// The plain run also asks every planted version to fail, so a rule check that cannot tell it from the real one fails the run.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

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

}  // namespace

int main(int argc, char** argv) {
  std::string plant;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--plant") == 0 && i + 1 < argc) plant = argv[++i];
  }

  if (plant == "chunk-per-bit") {
    CheckPlacement(PlaceChunkPerBit);
  } else if (!plant.empty()) {
    std::printf("unknown planted defect '%s'\n", plant.c_str());
    return 2;
  } else {
    CheckPlacement([](uint32_t m, uint32_t s) { return PlaceSegment(m, s); });

    // The planted defect has to be told apart from the real thing.
    const int before = g_failed;
    const int checks_before = g_checks;
    g_quiet = true;
    CheckPlacement(PlaceChunkPerBit);
    g_quiet = false;
    const int caught = g_failed - before;
    g_failed = before;  // the planted run's failures are the expected result, not this run's
    g_checks = checks_before;
    CHECK(caught > 0);
  }

  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
