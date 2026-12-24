#pragma once
//
// Photos of a picture that is not 16:9.
//
// The game draws every picture into a 16:9 image. In a window of another shape the 3D picture lies in it
// squeezed (or stretched) sideways, and only the present gives it its shape back (ultrawide.h). A photo is
// copied from that image, before the present, so it has to be given its shape here:
//
//   ToShape    the whole picture at its own shape: a 16:10 one in 2560x1440 becomes 2560x1600.
//   FillWith16x9  for a photo that has to stay 16:9 (the game's album): the middle 16:9 part of the picture, over
//              the whole image. That is the view the game itself has at 16:9.
//
// Pixels are four bytes, in any channel order. Nothing here needs the game or the renderer
// (picture_shape_test.cpp).
//
// Threading: pure functions, any thread.
//

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "frame_fit.h"

namespace mc::frame {

// The part [start, start + length) of a line of `count` pixels, as `out_count` pixels: for each one the four
// source pixels it is made of and their weights (Catmull-Rom, the ends repeated).
struct ResampleTap {
  uint32_t at[4];
  float weight[4];
};
inline std::vector<ResampleTap> ResampleTaps(uint32_t count, double start, double length, uint32_t out_count) {
  std::vector<ResampleTap> taps(out_count);
  for (uint32_t i = 0; i < out_count; ++i) {
    const double pos = start + (double(i) + 0.5) * length / double(out_count) - 0.5;
    const double base = std::floor(pos);
    const float t = float(pos - base);
    ResampleTap& tap = taps[i];
    for (int k = 0; k < 4; ++k) {
      tap.at[k] = uint32_t(std::clamp<int64_t>(int64_t(base) + k - 1, 0, int64_t(count) - 1));
    }
    tap.weight[0] = ((-0.5f * t + 1.0f) * t - 0.5f) * t;
    tap.weight[1] = (1.5f * t - 2.5f) * t * t + 1.0f;
    tap.weight[2] = ((-1.5f * t + 2.0f) * t + 0.5f) * t;
    tap.weight[3] = (0.5f * t - 0.5f) * t * t;
  }
  return taps;
}

inline uint8_t ResampleByte(const ResampleTap& tap, const uint8_t* a, const uint8_t* b, const uint8_t* c,
                            const uint8_t* d) {
  const float v = tap.weight[0] * *a + tap.weight[1] * *b + tap.weight[2] * *c + tap.weight[3] * *d;
  return uint8_t(std::clamp(v + 0.5f, 0.0f, 255.0f));
}

// A picture of `width` x `height` (rows of `pitch` bytes) at `aspect`, rows packed, its size in *size
// (PictureSizeOf: nothing of the source is lost). Empty when the picture is 16:9 or there is none: the source is
// already right.
inline std::vector<uint8_t> ToShape(const uint8_t* source, uint32_t width, uint32_t height, size_t pitch,
                                    double aspect, PictureSize* size) {
  *size = PictureSize{width, height};
  std::vector<uint8_t> out;
  if (!source || !width || !height || pitch < size_t(width) * 4 || !(IsWide(aspect) || IsTall(aspect))) return out;
  *size = PictureSizeOf(width, height, aspect);
  const size_t row = size_t(size->w) * 4;
  out.resize(row * size->h);
  if (IsTall(aspect)) {
    const auto taps = ResampleTaps(height, 0.0, height, size->h);
    for (uint32_t y = 0; y < size->h; ++y) {
      const ResampleTap& tap = taps[y];
      const uint8_t* rows[4];
      for (int k = 0; k < 4; ++k) rows[k] = source + size_t(tap.at[k]) * pitch;
      uint8_t* to = out.data() + size_t(y) * row;
      for (size_t x = 0; x < row; ++x) to[x] = ResampleByte(tap, rows[0] + x, rows[1] + x, rows[2] + x, rows[3] + x);
    }
    return out;
  }
  const auto taps = ResampleTaps(width, 0.0, width, size->w);
  for (uint32_t y = 0; y < height; ++y) {
    const uint8_t* from = source + size_t(y) * pitch;
    uint8_t* to = out.data() + size_t(y) * row;
    for (uint32_t x = 0; x < size->w; ++x, to += 4) {
      const ResampleTap& tap = taps[x];
      const uint8_t* p[4];
      for (int k = 0; k < 4; ++k) p[k] = from + size_t(tap.at[k]) * 4;
      for (int c = 0; c < 4; ++c) to[c] = ResampleByte(tap, p[0] + c, p[1] + c, p[2] + c, p[3] + c);
    }
  }
  return out;
}

// The middle 16:9 part of a picture shown at `aspect`, over the whole image, in place. False (and nothing
// touched) when the picture is 16:9 already.
inline bool FillWith16x9(uint8_t* pixels, uint32_t width, uint32_t height, size_t pitch, double aspect) {
  if (!pixels || !width || !height || pitch < size_t(width) * 4) return false;
  const size_t row = size_t(width) * 4;
  if (IsTall(aspect)) {
    const double part = double(height) * UiHeightFraction(aspect);
    const auto taps = ResampleTaps(height, (double(height) - part) * 0.5, part, height);
    std::vector<uint8_t> copy(row * height);
    for (uint32_t y = 0; y < height; ++y) std::memcpy(copy.data() + size_t(y) * row, pixels + size_t(y) * pitch, row);
    for (uint32_t y = 0; y < height; ++y) {
      const ResampleTap& tap = taps[y];
      const uint8_t* rows[4];
      for (int k = 0; k < 4; ++k) rows[k] = copy.data() + size_t(tap.at[k]) * row;
      uint8_t* to = pixels + size_t(y) * pitch;
      for (size_t x = 0; x < row; ++x) to[x] = ResampleByte(tap, rows[0] + x, rows[1] + x, rows[2] + x, rows[3] + x);
    }
    return true;
  }
  if (IsWide(aspect)) {
    const double part = double(width) * UiFraction(aspect);
    const auto taps = ResampleTaps(width, (double(width) - part) * 0.5, part, width);
    std::vector<uint8_t> line(row);
    for (uint32_t y = 0; y < height; ++y) {
      uint8_t* to = pixels + size_t(y) * pitch;
      std::memcpy(line.data(), to, row);
      for (uint32_t x = 0; x < width; ++x, to += 4) {
        const ResampleTap& tap = taps[x];
        const uint8_t* p[4];
        for (int k = 0; k < 4; ++k) p[k] = line.data() + size_t(tap.at[k]) * 4;
        for (int c = 0; c < 4; ++c) to[c] = ResampleByte(tap, p[0] + c, p[1] + c, p[2] + c, p[3] + c);
      }
    }
    return true;
  }
  return false;
}

}  // namespace mc::frame
