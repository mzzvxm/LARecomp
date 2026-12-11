#include "texture_format.h"

#include <algorithm>
#include <array>
#include <cstdint>

int main() {
  using mcla::native_gfx::SwapTextureData;
  SwapTextureData(1, nullptr, 10);
  for (uint32_t mode = 0; mode <= 4; ++mode) {
    for (size_t offset = 0; offset < 4; ++offset) {
      for (size_t length = 0; length <= 40; ++length) {
        std::array<uint8_t, 48> actual{}, expected{};
        for (size_t i = 0; i < actual.size(); ++i) actual[i] = expected[i] = uint8_t(i);
        const size_t unit = mode == 1 ? 2 : (mode == 2 || mode == 3 ? 4 : 1);
        for (size_t i = 0; i + unit <= length; i += unit) {
          auto first = expected.begin() + offset + i;
          if (mode == 1 || mode == 2) std::reverse(first, first + unit);
          if (mode == 3) std::rotate(first, first + 2, first + 4);
        }
        SwapTextureData(mode, actual.data() + offset, length);
        if (actual != expected) return 1;
      }
    }
  }
}
