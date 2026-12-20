#pragma once

#include <string_view>

#include "prompt_art.h"

namespace larecomp::prompts {

// Draw at the prompt's small on-screen size first: a solid left button or
// wheel must survive scaling, while the two outside marks suggest rotation.
inline Bitmap CameraMouseArt(bool wheel) {
  constexpr std::string_view drag[] = {
      "......####......", ".....##..##.....", ".....###..#.....", ".....###..#.....",
      ".....###..#.....", ".##..######..##.", "##...#....#...##", "#....#....#....#",
      "#....#....#....#", ".##..#....#..##.", "..#..#....#..#..", ".....#....#.....",
      ".....#....#.....", ".....##..##.....", "......####......", "................"};
  constexpr std::string_view zoom[] = {
      ".....######.....", "....##....##....", "...##..##..##...", "...#...##...#...",
      "...#...##...#...", "...#...##...#...", "...#........#...", "...##########...",
      "...#........#...", "...#........#...", "...#........#...", "...#........#...",
      "...#........#...", "...##......##...", "....##....##....", ".....######....."};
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

}  // namespace larecomp::prompts
