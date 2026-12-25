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
  // The cut-out test: the game's constants untouched by default.
  if (ParseCutoutTest("game") != CutoutTest::kGame || ParseCutoutTest("") != CutoutTest::kGame ||
      ParseCutoutTest("never") != CutoutTest::kNever || ParseCutoutTest("half") != CutoutTest::kHalf) return 24;
  float threshold = -std::numeric_limits<float>::infinity();
  uint32_t mask = 0x1234u;
  ApplyCutoutTest(CutoutTest::kGame, threshold, mask);
  if (threshold != -std::numeric_limits<float>::infinity() || mask != 0x1234u) return 25;
  ApplyCutoutTest(CutoutTest::kNever, threshold, mask);
  if (threshold != (std::numeric_limits<float>::max)() || mask != 0x1234u || !(1.0e30f - threshold < 0.0f)) return 26;
  ApplyCutoutTest(CutoutTest::kHalf, threshold, mask);
  if (threshold != 0.5f || mask != 0u) return 27;
  // The passes: depth only is a pre-pass on the main depth and a shadow map anywhere else. By day
  // a frame has two main colour clears, and the draws with colour between them are the pre-pass.
  // (main depth, writes colour, main picture, collector shader)
  if (ClassifyCutout(true, false, false, false) != CutoutPass::kPrePass ||
      ClassifyCutout(false, false, false, false) != CutoutPass::kShadow ||
      ClassifyCutout(false, true, true, false) != CutoutPass::kElsewhere ||
      ClassifyCutout(true, true, false, false) != CutoutPass::kElsewhere) return 28;
  if (ClassifyCutout(true, true, true, true) != CutoutPass::kPrePassColour ||
      ClassifyCutout(true, true, true, false) != CutoutPass::kColour) return 42;
  if (ParseCutoutLeaveOut("none") != CutoutLeaveOut::kNone || ParseCutoutLeaveOut("prepass") != CutoutLeaveOut::kPrePass ||
      ParseCutoutLeaveOut("colour") != CutoutLeaveOut::kColour || ParseCutoutLeaveOut("shadows") != CutoutLeaveOut::kShadows) return 35;
  const CutoutAction nothing, out{true, false, false}, no_depth{false, true, false}, own_depth{false, false, true},
      cleared{false, false, false, true};
  constexpr CutoutPass kPasses[] = {CutoutPass::kShadow, CutoutPass::kPrePass, CutoutPass::kPrePassColour,
                                    CutoutPass::kColour, CutoutPass::kElsewhere};
  for (const CutoutPass p : kPasses) {
    if (ActOnCutout(CutoutLeaveOut::kNone, false, p, true, false, false, false) != nothing) return 36;
    // Each leave-out takes its own pass and no other.
    if (ActOnCutout(CutoutLeaveOut::kShadows, false, p, true, false, false, false) != (p == CutoutPass::kShadow ? out : nothing) ||
        ActOnCutout(CutoutLeaveOut::kPrePass, false, p, true, false, false, false) != (p == CutoutPass::kPrePass ? out : nothing) ||
        ActOnCutout(CutoutLeaveOut::kColour, false, p, true, false, false, false) != (p == CutoutPass::kColour ? out : nothing)) return 37;
  }
  if (ActOnCutout(CutoutLeaveOut::kNone, true, CutoutPass::kPrePass, true, false, false, false) != out ||
      ActOnCutout(CutoutLeaveOut::kNone, true, CutoutPass::kPrePass, true, false, true, false) != no_depth ||
      // The day pre-pass keeps its depth writes, so that the nearest leaf's shadow wins.
      ActOnCutout(CutoutLeaveOut::kNone, true, CutoutPass::kPrePassColour, true, false, false, false) != cleared ||
      ActOnCutout(CutoutLeaveOut::kNone, true, CutoutPass::kPrePassColour, true, false, true, false) != cleared ||
      ActOnCutout(CutoutLeaveOut::kNone, true, CutoutPass::kShadow, true, false, false, false) != nothing) return 38;
  if (ActOnCutout(CutoutLeaveOut::kNone, true, CutoutPass::kColour, true, false, false, true) != own_depth ||
      ActOnCutout(CutoutLeaveOut::kPrePass, false, CutoutPass::kColour, true, false, false, true) != own_depth ||
      ActOnCutout(CutoutLeaveOut::kNone, true, CutoutPass::kColour, true, true, false, true) != nothing ||
      ActOnCutout(CutoutLeaveOut::kNone, true, CutoutPass::kColour, false, false, false, true) != nothing) return 39;
  // late_depth by itself: Intel Arc on Direct3D 12 only.
  if (!ClearsPrePassDepth(true, true) || ClearsPrePassDepth(true, false) || ClearsPrePassDepth(false, true)) return 44;
  const CutoutFix fix = ParseCutoutFix("auto");
  if (ParseCutoutFix("") != CutoutFix::kAuto || !FixesCutouts(fix, true, true) || FixesCutouts(fix, false, true) ||
      FixesCutouts(fix, true, false) || !FixesCutouts(ParseCutoutFix("on"), false, false) ||
      FixesCutouts(ParseCutoutFix("off"), true, true)) return 43;
  CutoutPasses passes;
  const CutoutClass night{0, 0, 4, 0, true, true, true, false, false, false, true, false, true};
  const CutoutClass colour{1, 15, 6, 1, true, true, false, false, false, false, true, true, true, false, true, 12};
  passes.Add(night, out);
  passes.Add(colour, own_depth);
  passes.Add(night, no_depth);
  if (passes.Describe() !=
      "2 (1 left out, 1 depth off, 0 depth on): main depth, 0 colour targets, mask 0, depth > written, coverage solid, after 0 colour clears; "
      "1 (0 left out, 0 depth off, 1 depth on): main depth, 1 colour targets, mask 15, depth >= read, coverage dithered, main picture, format 12, after 1 colour clears") return 40;
  for (uint8_t f = 0; f < 8; ++f) {
    for (uint8_t m = 0; m < 4; ++m) passes.Add(CutoutClass{1, m, f}, nothing);
  }
  if (passes.used != CutoutPasses::kMost || passes.beyond != 2) return 41;
  CutoutCounts counts;
  counts.Add(false, false, true, true);
  if (counts != CutoutCounts{}) return 29;
  counts.Add(true, true, true, false);
  counts.Add(false, true, false, true);
  if (counts != CutoutCounts{1, 1, 1, 1, 1, 1}) return 30;
  CutoutReport report;
  if (report.Due(0.0, false, "a") || report.Due(1.0, true, "a") || report.Due(5.9, true, "a")) return 31;
  if (report.Due(6.0, false, "a") || report.Due(7.0, true, "a")) return 32;  // the wait starts again
  if (!report.Due(12.0, true, "a") || report.Due(30.0, true, "a")) return 33;
  if (!report.Due(31.0, true, "b") || report.Due(32.0, true, "a") || !report.Due(41.0, true, "a")) return 34;
  return 0;
}
