#include "gather_constant_bank.h"
#include "collect_deltas.h"
#include "draw_delta_indices.h"
#include "records.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <new>
#include <vector>

using mcla::gpu::GatherConstantBank;

struct Result {
  std::array<uint8_t, 64> indices{};
  uint32_t count = 99;
  uint32_t masked = 7;
  uint32_t unmasked = 9;
  bool operator==(const Result&) const = default;
};

void Collect(Result& out, bool valid, bool verify, uint64_t dirty, uint64_t changed) {
  out.count = 0;
  for (uint32_t i = 0; i < 64; ++i) {
    const bool named = (dirty & (uint64_t(1) << (63 - i))) != 0;
    const bool differs = (changed & (uint64_t(1) << (63 - i))) != 0;
    if (valid && ((!verify && !named) || !differs)) continue;
    out.indices[out.count++] = uint8_t(i);
    if (!valid || named) ++out.masked;
    else ++out.unmasked;
  }
}

// Only the collected prefix is part of the record. The unused tail may contain
// arbitrary bytes, including when no bank was read at all.
bool IndexPrefixMatches(bool valid, bool verify, uint64_t dirty, uint64_t changed,
                        bool wrong_extra_index) {
  std::array<uint8_t, 64 * 64> bank{}, shadow{};
  for (uint32_t i = 0; i < 64; ++i)
    if (changed & (uint64_t(1) << (63 - i))) bank[i * 64] = 1;
  Result zero, poison;
  zero.count = 0;
  poison.count = 0xdeadbeef;
  poison.indices.fill(0xa5);
  auto gather = [&](Result& r) {
    GatherConstantBank(valid, verify, dirty, r.count, [&] {
      mcla::gpu::CollectDeltas(bank.data(), shadow.data(), valid, dirty, verify,
                               r.indices, r.count, r.masked, r.unmasked);
    });
  };
  gather(zero);
  gather(poison);
  if (zero.count != poison.count || zero.masked != poison.masked || zero.unmasked != poison.unmasked)
    return false;
  std::vector<uint8_t> expected_indices(zero.count + 1, 0x7e), actual_indices(zero.count + 1, 0x7e);
  mcla::gpu::CopyDrawDeltaIndices(expected_indices.data(), zero.indices.data(), zero.count);
  mcla::gpu::CopyDrawDeltaIndices(actual_indices.data(), poison.indices.data(), poison.count);
  if (wrong_extra_index && poison.count < poison.indices.size())
    actual_indices[poison.count] = poison.indices[poison.count];
  const auto layout = mcla::gpu::ComputeDrawLayout(0, zero.count, 0, 0);
  std::vector<uint8_t> expected(layout.payload_bytes, 0), actual(layout.payload_bytes, 0);
  auto write = [&](std::vector<uint8_t>& bytes, const Result& result) {
    auto* record = new (bytes.data()) mcla::gpu::DrawRecord{};
    record->vs_delta_count = uint16_t(result.count);
    mcla::gpu::CopyDrawDeltaIndices(bytes.data() + layout.vs_indices,
                                    result.indices.data(), result.count);
  };
  write(expected, zero);
  write(actual, poison);
  if (wrong_extra_index && poison.count < poison.indices.size()) {
    auto* record = reinterpret_cast<mcla::gpu::DrawRecord*>(actual.data());
    ++record->vs_delta_count;
  }
  return expected == actual && expected_indices == actual_indices;
}

int main() {
  const uint64_t masks[] = {0, 1, 1ull << 63, 0x5555555555555555ull, ~0ull};
  for (bool valid : {false, true}) for (bool verify : {false, true})
    for (uint64_t dirty : masks) for (uint64_t changed : masks) {
      if (!IndexPrefixMatches(valid, verify, dirty, changed, false)) {
        std::puts("unused index tail changed a record");
        return 1;
      }
      Result expected, actual;
      expected.indices.fill(0xa5);
      actual.indices.fill(0xa5);
      Collect(expected, valid, verify, dirty, changed);
      int calls = 0;
      std::array<uint8_t, 64 * 64> bank{}, shadow{};
      for (uint32_t i = 0; i < 64; ++i) {
        if (changed & (uint64_t(1) << (63 - i))) bank[i * 64] = 1;
      }
      GatherConstantBank(valid, verify, dirty, actual.count, [&] {
        ++calls;
        mcla::gpu::CollectDeltas(bank.data(), shadow.data(), valid, dirty, verify,
                                 actual.indices, actual.count, actual.masked, actual.unmasked);
      });
      const bool empty_fast_path = valid && !verify && dirty == 0;
      if (!(expected == actual) || calls != (empty_fast_path ? 0 : 1)) {
        std::printf("constant bank mismatch: valid=%d verify=%d dirty=%llu\n", valid,
                    verify, static_cast<unsigned long long>(dirty));
        return 1;
      }
    }
  if (IndexPrefixMatches(true, false, 0, 0, true)) {
    std::puts("extra-index control was not detected");
    return 1;
  }
  std::puts("constant bank output and counters match");
}
