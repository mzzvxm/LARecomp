#include "draw_delta_indices.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>

using mcla::gpu::CopyDrawDeltaIndices;

int main() {
  std::array<uint8_t, 64> source{};
  for (size_t i = 0; i < source.size(); ++i) source[i] = uint8_t(i * 37 + 11);
  for (size_t count = 0; count <= source.size(); ++count) {
    std::array<uint8_t, 68> actual{};
    std::array<uint8_t, 68> expected{};
    actual.fill(0xa5);
    expected.fill(0xa5);
    for (size_t i = 0; i < count; ++i) expected[i + 2] = source[i];
    int copies = 0;
    CopyDrawDeltaIndices(actual.data() + 2, source.data(), count,
                         [&](void* dest, const void* src, size_t n) {
                           ++copies;
                           std::memcpy(dest, src, n);
                         });
    if (actual != expected || copies != (count != 0 ? 1 : 0)) {
      std::printf("delta index copy differs for count %zu\n", count);
      return 1;
    }
    actual.fill(0xa5);
    CopyDrawDeltaIndices(actual.data() + 2, source.data(), count);
    if (actual != expected) {
      std::printf("production delta index overload differs for count %zu\n", count);
      return 1;
    }
  }
  std::puts("delta index records match for every count");
}
