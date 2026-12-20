#pragma once

#include <string_view>

#include "prompt_art.h"

namespace larecomp::prompts {

// Draw at the prompt's real 64x64 size: Rotate and Zoom use the same mouse
// silhouette, with curved drag arrows outside Rotate and a highlighted wheel
// under Zoom. Pan's keyboard prompt is the fixed W/A/S/D key cluster.
inline Bitmap CameraMouseArt(bool wheel) {
  constexpr std::string_view drag[] = {
      ".....######.....", "....##....##....", "....####...#....", "...#####...#....",
      "..######...#....", ".##.####...#....", "##..####...#....", "#...#......#.##.",
      "##..########..##", ".##.#......#...#", "....#......#..##", "....#......#.##.",
      "....#......###..", "....#......##...", "....##....##....", ".....######....."};
  constexpr std::string_view zoom[] = {
      ".....######.....", "....##....##....", "....#..##..#....", "...##..##..#....",
      "..###..##..#....", ".##.#..##..#....", "##..#..##..#....", "#...#......#.##.",
      "##..########..##", ".##.#......#...#", "....#......#..##", "....#......#.##.",
      "....#......###..", "....#......##...", "....##....##....", ".....######....."};
  Bitmap result = MakeBitmap(64, 64);
  for (int y = 0; y < 16; ++y) for (int x = 0; x < 16; ++x) {
    if ((wheel ? zoom[y] : drag[y])[x] != '#') continue;
    for (int dy = 0; dy < 4; ++dy) for (int dx = 0; dx < 4; ++dx) {
      const size_t i = (size_t(y * 4 + dy) * 64 + size_t(x * 4 + dx)) * 4;
      result.rgba[i] = result.rgba[i + 1] = result.rgba[i + 2] = result.rgba[i + 3] = 255;
    }
  }
  return result;
}

inline Bitmap CameraKeyClusterArt() {
  Bitmap result = MakeBitmap(64, 64);
  auto fill = [&](int x0, int y0, int x1, int y1, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) {
      const size_t i = (size_t(y) * 64 + size_t(x)) * 4;
      result.rgba[i] = r; result.rgba[i + 1] = g; result.rgba[i + 2] = b; result.rgba[i + 3] = a;
    }
  };
  constexpr std::string_view w[] = {"#...#", "#...#", "#...#", "#.#.#", "#.#.#", "#.#.#", ".#.#."};
  constexpr std::string_view a[] = {".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#"};
  constexpr std::string_view s[] = {".####", "#....", "#....", ".###.", "....#", "....#", "####."};
  constexpr std::string_view d[] = {"####.", "#...#", "#...#", "#...#", "#...#", "#...#", "####."};
  auto key = [&](int x0, int y0, int wd, int ht, const std::string_view* glyph) {
    fill(x0, y0, x0 + wd - 1, y0 + ht - 1, 255, 255, 255, 255);
    fill(x0 + 2, y0 + 2, x0 + wd - 3, y0 + ht - 3, 0, 0, 0, 0);
    const int gx = x0 + (wd - 10) / 2, gy = y0 + (ht - 14) / 2;
    for (int r = 0; r < 7; ++r) for (int c = 0; c < 5; ++c) {
      if (glyph[r][c] != '#') continue;
      fill(gx + c * 2, gy + r * 2, gx + c * 2 + 1, gy + r * 2 + 1, 255, 255, 255, 255);
    }
  };
  key(22, 2, 20, 21, w);
  key(1, 37, 19, 24, a);
  key(22, 37, 20, 24, s);
  key(43, 37, 20, 24, d);
  return result;
}

}  // namespace larecomp::prompts
