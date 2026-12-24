#include <cmath>

#include "compat_switches.h"

using namespace mcla::gpu;
using namespace mcla::gpu::compat;
using format::TextureDecompress;

int main() {
  // Decompression: nothing by default or for a word it does not know.
  if (ParseCpuDecompress("off") != CpuDecompress::kOff || ParseCpuDecompress("bc") != CpuDecompress::kOff) return 1;
  constexpr TextureDecompress kinds[] = {TextureDecompress::kNone, TextureDecompress::kDXT1,
                                         TextureDecompress::kDXT2_3, TextureDecompress::kDXT4_5};
  const struct { const char* word; bool expected[4]; } rows[] = {
      {"off", {false, false, false, false}},
      {"dxt3", {false, false, true, false}},
      {"dxt5", {false, false, false, true}},
      {"all", {false, true, true, true}},
  };
  for (const auto& row : rows) {
    for (int i = 0; i < 4; ++i) {
      if (Decompresses(ParseCpuDecompress(row.word), kinds[i]) != row.expected[i]) return 2;
    }
  }
  // The alpha threshold: the default is the smallest normal float, as it was.
  if (g_alpha_floor != kAlphaFloorDefault) return 3;
  if (NextAbove(0.0f, kAlphaFloorDefault) != 1.17549435e-38f) return 4;
  if (NextAbove(0.0f, kAlphaFloorCoarse) != 1.0f / 8192.0f) return 5;
  // A reference above the floor keeps its own next float with either.
  for (const float floor : {kAlphaFloorDefault, kAlphaFloorCoarse}) {
    if (NextAbove(1.0f / 255.0f, floor) != std::nextafter(1.0f / 255.0f, 1.0f)) return 6;
    if (NextAbove(0.5f, floor) != std::nextafter(0.5f, 1.0f)) return 7;
  }
  // Discard: only when asked, only on D3D12, only targets.
  if (!DiscardsAtCreation(true, true, true)) return 8;
  if (DiscardsAtCreation(false, true, true) || DiscardsAtCreation(true, false, true) ||
      DiscardsAtCreation(true, true, false)) return 9;
  // The log line.
  if (!Describe(CpuDecompress::kOff, false, false).empty()) return 10;
  if (Describe(CpuDecompress::kDxt5, true, true) !=
      "mcla_gpu_cpu_decompress = dxt5, mcla_gpu_alpha_floor_coarse = true, mcla_gpu_discard_new_targets = true") return 11;
  return 0;
}
