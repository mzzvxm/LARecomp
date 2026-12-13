#include "draw_be_words.h"

#include <array>
#include <cstdint>
#include <cstdio>

using namespace mcla::gpu;

int main() {
  std::array<uint8_t, 4 * 64 + 16> input{};
  for (size_t i = 0; i < input.size(); ++i) input[i] = uint8_t((i * 179 + 37) ^ (i >> 2));
  for (size_t offset = 0; offset < 16; ++offset) {
    for (size_t count = 0; count <= 64; ++count) {
      std::array<uint32_t, 66> actual, expected;
      actual.fill(0xa5a5a5a5u);
      expected = actual;
      for (size_t i = 0; i < count; ++i) {
        const uint8_t* p = input.data() + offset + 4 * i;
        expected[i + 1] = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 |
                          uint32_t(p[2]) << 8 | uint32_t(p[3]);
      }
      CopyDrawBeWords(actual.data() + 1, input.data() + offset, count);
      if (actual != expected) {
        std::fprintf(stderr, "wrong words at offset %zu, count %zu\n", offset, count);
        return 1;
      }
    }
  }
  return 0;
}
