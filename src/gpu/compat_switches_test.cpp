#include <cmath>

#include "backend_choice.h"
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
  // The D3D12 switches: nothing on another backend, everything with "all".
  const D3D12Switches none, every{true, true, true}, one{true, false, false};
  if (EffectiveD3D12(every, true, false) != none) return 12;
  if (EffectiveD3D12(none, true, true) != every) return 13;
  if (EffectiveD3D12(one, false, true) != one || EffectiveD3D12(none, false, true) != none) return 14;
  if (ViewLevels(none, 9) != 9 || ViewLevels(one, 9) != 1) return 15;
  if (Describe(CpuDecompress::kOff, false, false, D3D12Switches{true, true, false}, true) !=
      "mcla_gpu_d3d12_no_mips = true, "
      "mcla_gpu_d3d12_static_depth_bias = true, mcla_gpu_d3d12_compare_all = true") return 16;
  // Memory of its own for textures: by itself on Intel Arc's D3D12 only, and never for a target.
  const OwnTextures automatic = ParseOwnTextures("auto");
  if (ParseOwnTextures("") != OwnTextures::kAuto || automatic != OwnTextures::kAuto) return 17;
  if (!OwnsMemory(automatic, true, true, true)) return 18;
  if (OwnsMemory(automatic, true, false, true) || OwnsMemory(automatic, false, true, true) ||
      OwnsMemory(automatic, true, true, false)) return 19;
  if (!OwnsMemory(ParseOwnTextures("on"), true, false, true) || OwnsMemory(ParseOwnTextures("on"), false, false, true) ||
      OwnsMemory(ParseOwnTextures("on"), true, false, false)) return 20;
  if (OwnsMemory(ParseOwnTextures("off"), true, true, true)) return 21;
  // By itself it is for Arc alone, not for Intel's UHD or Iris or another vendor's "Arc".
  using mcla::gpu::IsIntelArc;
  if (!IsIntelArc(0x8086, "Intel(R) Arc(TM) A750 Graphics")) return 22;
  if (IsIntelArc(0x8086, "Intel(R) UHD Graphics") || IsIntelArc(0x8086, "Intel(R) Iris(R) Xe Graphics") ||
      IsIntelArc(0x10DE, "Arc")) return 23;
  return 0;
}
