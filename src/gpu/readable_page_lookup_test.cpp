#include "readable_page_lookup.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <random>

namespace {
constexpr uint32_t kSlots = 2048;
using Slots = std::array<uint64_t, kSlots>;

bool Reference(const Slots& slots, uint64_t generation, uint32_t first, uint32_t last) {
  uint32_t page = first;
  while (page <= last && slots[mcla::gpu::readable_page::Slot(page)] == (generation | page)) {
    ++page;
  }
  return page > last;
}

int failures = 0;
void Check(const Slots& slots, uint64_t generation, uint32_t first, uint32_t last) {
  if (mcla::gpu::readable_page::Contains(slots.data(), generation, first, last) !=
      Reference(slots, generation, first, last)) {
    ++failures;
  }
}
}  // namespace

int main() {
  Slots slots{};
  constexpr uint64_t gen = uint64_t{3} << 32;
  constexpr uint32_t first = 0x1234;
  // A miss, a hit, and a different page with the same direct-mapped slot.
  Check(slots, gen, first, first);
  slots[mcla::gpu::readable_page::Slot(first)] = gen | first;
  Check(slots, gen, first, first);
  uint32_t collision = first + 1;
  while (mcla::gpu::readable_page::Slot(collision) != mcla::gpu::readable_page::Slot(first)) {
    ++collision;
  }
  Check(slots, gen, collision, collision);
  slots[mcla::gpu::readable_page::Slot(collision)] = gen | collision;
  Check(slots, gen, first, first);
  Check(slots, gen, collision, collision);
  // A present invalidates old hits even when the page stays in the slot.
  Check(slots, uint64_t{4} << 32, collision, collision);
  // Multi-page hits and misses, including an unpopulated interior page.
  slots.fill(0);
  for (uint32_t p = first; p < first + 16; ++p) {
    slots[mcla::gpu::readable_page::Slot(p)] = gen | p;
  }
  Check(slots, gen, first, first + 15);
  slots[mcla::gpu::readable_page::Slot(first + 7)] = 0;
  Check(slots, gen, first, first + 15);
  // Failing control: accepting a collision without matching the page must differ.
  if (Reference(slots, gen, collision, collision)) ++failures;
  std::mt19937 rng(0x57221);
  for (int i = 0; i < 250000; ++i) {
    const uint32_t page = rng() & 0xfffff;
    const uint32_t count = 1 + (rng() % 16);
    const uint32_t last = (page + count - 1 < 0x100000) ? page + count - 1 : 0xfffff;
    if (rng() & 1) slots[mcla::gpu::readable_page::Slot(page)] = gen | page;
    Check(slots, gen, page, last);
  }
  if (failures) std::printf("FAIL: %d differing cache answers\n", failures);
  else std::puts("PASS: page lookup agrees with the original, including collisions and generation");
  return failures ? 1 : 0;
}
