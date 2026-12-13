#include "gather_constant_bank.h"
#include "collect_deltas.h"

#include <array>
#include <cstdint>
#include <cstdio>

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

int main() {
  const uint64_t masks[] = {0, 1, 1ull << 63, 0x5555555555555555ull, ~0ull};
  for (bool valid : {false, true}) for (bool verify : {false, true})
    for (uint64_t dirty : masks) for (uint64_t changed : masks) {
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
  std::puts("constant bank output and counters match");
}
