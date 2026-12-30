#include "draw_slicing.h"

using namespace mcla::native_gfx;

int main() {
  for (unsigned type = 0; type < 16; ++type) {
    DrawSlice slice{};
    DrawSlicer empty(type, 0), full(type, 65535);
    if (empty.Next(slice) || !full.valid() || !full.Next(slice) || slice.start ||
        slice.count != 65535 || full.Next(slice)) return 1;

    DrawSlicer large(type, 150001);
    const bool supported = (type >= 1 && type <= 6) || type == 8 || type == 12 || type == 13;
    if (large.valid() != supported) return 2;
    if (!supported) {
      if (!large.Next(slice) || slice.count != 150001 || large.Next(slice)) return 3;
      continue;
    }
    unsigned end = 0, packets = 0;
    while (large.Next(slice)) {
      unsigned shared = type == 3 ? 1 : (type == 5 || type == 6) ? 2 : 0;
      if (slice.start != (packets ? end - shared : 0) || ++packets > 3) return 4;
      end = slice.start + slice.count;
      const unsigned limit = type == 13 ? 65528 : (type == 2 || type == 4 || type == 8) ? 65532 : 65534;
      if (packets < 3 && slice.count != limit) return 5;
    }
    if (packets != 3 || end != 150001) return 6;
  }
}
