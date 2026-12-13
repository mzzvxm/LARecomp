#include "draw_layout_once.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace mcla::gpu;

int main() {
  // Indexed and inline records with repeated, sparse and full-sized state.
  const std::array<std::array<uint32_t, 4>, 6> draws{{
      {{0, 0, 0, 0}}, {{0, 0, 0, 0}}, {{3, 1, 4, 0}},
      {{16, 64, 63, 19}}, {{1, 7, 0, 128}}, {{2, 0, 8, 1}},
  }};
  bool caught_wrong_pixel_layout = false;
  for (const auto& d : draws) {
    const auto old = ComputeDrawLayout(d[0], d[1], d[2], d[3]);
    unsigned calls = 0;
    bool same = false;
    WithDrawLayout(d[0], d[1], d[2], d[3], [&](const DrawRecordLayout& actual) {
      ++calls;
      same = actual.decl == old.decl && actual.vs_indices == old.vs_indices &&
             actual.ps_indices == old.ps_indices && actual.vs_blocks == old.vs_blocks &&
             actual.ps_blocks == old.ps_blocks && actual.inline_data == old.inline_data &&
             actual.payload_bytes == old.payload_bytes;
      std::vector<uint8_t> a(old.payload_bytes, 0xa5), b(actual.payload_bytes, 0xa5);
      if (same) {
        for (uint32_t i = 0; i < d[1]; ++i) {
          a[old.vs_indices + i] = uint8_t(i + 1);
          b[actual.vs_indices + i] = uint8_t(i + 1);
        }
        for (uint32_t i = 0; i < d[2]; ++i) {
          a[old.ps_indices + i] = uint8_t(i + 17);
          b[actual.ps_indices + i] = uint8_t(i + 17);
        }
        same = a == b;
        if (d[1] && d[2]) {
          auto wrong = a;
          for (uint32_t i = 0; i < d[2]; ++i) wrong[old.ps_indices + i] = 0xa5;
          for (uint32_t i = 0; i < d[2]; ++i) wrong[old.vs_indices + i] = uint8_t(i + 17);
          caught_wrong_pixel_layout |= wrong != a;
        }
      }
    });
    if (calls != 1 || !same) {
      std::fprintf(stderr, "draw layout changed or callback count differs\n");
      return 1;
    }
  }
  if (!caught_wrong_pixel_layout) {
    std::fprintf(stderr, "wrong pixel-bank offset was not detected\n");
    return 1;
  }
  return 0;
}
