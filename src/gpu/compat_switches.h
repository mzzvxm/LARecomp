#pragma once
// Hidden switches for comparing on a graphics card that draws textures or foliage wrongly (set in
// larecomp.toml, read at start). Each is off by default. The rules are here so that they can be
// checked without the game.

#include <bit>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include "format.h"

namespace mcla::gpu::compat {

// Which block formats are decompressed to RGBA8 on the processor although the card could take them.
enum class CpuDecompress : uint8_t { kOff, kDxt3, kDxt5, kAll };

inline CpuDecompress ParseCpuDecompress(std::string_view text) {
  if (text == "dxt3") return CpuDecompress::kDxt3;
  if (text == "dxt5") return CpuDecompress::kDxt5;
  if (text == "all") return CpuDecompress::kAll;
  return CpuDecompress::kOff;
}

constexpr bool Decompresses(CpuDecompress mode, format::TextureDecompress kind) {
  switch (mode) {
    case CpuDecompress::kDxt3: return kind == format::TextureDecompress::kDXT2_3;
    case CpuDecompress::kDxt5: return kind == format::TextureDecompress::kDXT4_5;
    case CpuDecompress::kAll: return kind != format::TextureDecompress::kNone;
    case CpuDecompress::kOff: break;
  }
  return false;
}

// The smallest magnitude an alpha test's threshold takes when "greater than zero" becomes the
// ">=" the shaders run: the smallest normal float, or 2^-13 for a card that may flush or round it.
inline constexpr float kAlphaFloorDefault = 1.17549435e-38f;
inline constexpr float kAlphaFloorCoarse = 0x1p-13f;

// Written once at start, before the render thread reads it.
inline float g_alpha_floor = kAlphaFloorDefault;

// The next float above `v` (away from zero for a negative one), never closer to zero than `floor`.
inline float NextAbove(float v, float floor) {
  uint32_t bits = std::bit_cast<uint32_t>(v);
  bits = v >= 0.0f ? bits + 1 : bits - 1;
  float out = std::bit_cast<float>(bits);
  if (out > 0.0f && out < floor) {
    out = floor;
  } else if (out < 0.0f && out > -floor) {
    out = -floor;
  }
  return out;
}

// Whether a texture just created is discarded before its first use: D3D12 asks for that (or a
// clear, or a copy) of a render or depth target placed in a heap that was used before.
constexpr bool DiscardsAtCreation(bool enabled, bool d3d12, bool render_or_depth_target) {
  return enabled && d3d12 && render_or_depth_target;
}

// Textures that are only sampled and copied to, on Direct3D 12: whether each gets memory of its
// own (a committed resource, which comes zeroed) instead of a place in a shared heap (which this
// renderer's allocator does not zero). Intel's drivers can keep the old memory wherever such an
// upload is all zero, which shows as black or wrong 4x4 blocks around what is opaque.
enum class OwnTextures : uint8_t { kAuto, kOn, kOff };

inline OwnTextures ParseOwnTextures(std::string_view text) {
  if (text == "on") return OwnTextures::kOn;
  if (text == "off") return OwnTextures::kOff;
  return OwnTextures::kAuto;
}

// `sampled_only`: neither a render or depth target nor written by shaders.
constexpr bool OwnsMemory(OwnTextures mode, bool d3d12, bool intel_arc, bool sampled_only) {
  if (!d3d12 || !sampled_only || mode == OwnTextures::kOff) return false;
  return mode == OwnTextures::kOn || intel_arc;
}

// Switches that act on Direct3D 12 only, for telling apart what it does differently from Vulkan.
struct D3D12Switches {
  bool no_mips = false;            // textures and resolved pictures are read at their largest level only
  bool static_depth_bias = false;  // the depth bias is part of each pipeline, not set on the list
  bool discard_targets = false;    // mcla_gpu_discard_new_targets
  bool operator==(const D3D12Switches&) const = default;
};

// What runs: nothing outside D3D12; `all` turns every one of them on.
constexpr D3D12Switches EffectiveD3D12(const D3D12Switches& set, bool all, bool d3d12) {
  if (!d3d12) return {};
  if (all) return {true, true, true};
  return set;
}

// The mip levels a texture's view shows.
constexpr uint32_t ViewLevels(const D3D12Switches& on, uint32_t levels) {
  return on.no_mips ? 1u : levels;
}

// The one line for the log; empty when every switch is at its default.
inline std::string Describe(CpuDecompress mode, bool coarse_alpha_floor, bool discard_targets,
                            const D3D12Switches& set = {}, bool all = false) {
  std::string line;
  const auto add = [&line](std::string_view text) {
    if (!line.empty()) line += ", ";
    line += text;
  };
  if (mode == CpuDecompress::kDxt3) add("mcla_gpu_cpu_decompress = dxt3");
  if (mode == CpuDecompress::kDxt5) add("mcla_gpu_cpu_decompress = dxt5");
  if (mode == CpuDecompress::kAll) add("mcla_gpu_cpu_decompress = all");
  if (coarse_alpha_floor) add("mcla_gpu_alpha_floor_coarse = true");
  if (discard_targets) add("mcla_gpu_discard_new_targets = true");
  if (set.no_mips) add("mcla_gpu_d3d12_no_mips = true");
  if (set.static_depth_bias) add("mcla_gpu_d3d12_static_depth_bias = true");
  if (all) add("mcla_gpu_d3d12_compare_all = true");
  return line;
}

// Cut-out draws: an alpha test that can discard, or alpha to coverage.
enum class CutoutTest : uint8_t { kGame, kNever, kHalf };

inline CutoutTest ParseCutoutTest(std::string_view text) {
  if (text == "never") return CutoutTest::kNever;
  if (text == "half") return CutoutTest::kHalf;
  return CutoutTest::kGame;
}

// What a draw that runs the discarding pixel shader takes instead of the game's constants. The
// shader runs clip(alpha - threshold) before it works out the coverage, so a threshold nothing
// reaches drops alpha-to-coverage draws as well.
inline void ApplyCutoutTest(CutoutTest mode, float& threshold, uint32_t& alpha_to_mask) {
  if (mode == CutoutTest::kNever) {
    threshold = (std::numeric_limits<float>::max)();
  } else if (mode == CutoutTest::kHalf) {
    threshold = 0.5f;
    alpha_to_mask = 0;  // every sample covered
  }
}

// Which pass a cut-out draw belongs to. The game draws the main view's cut-outs twice: first a
// pre-pass, then the colour pass. At night the pre-pass writes depth only. By day it also writes
// colour into the main picture's target, where the sun's shadow is collected, and only its pixel
// shader tells it from the colour pass: it is the collector's.
enum class CutoutPass : uint8_t { kShadow, kPrePass, kPrePassColour, kColour, kElsewhere };

constexpr CutoutPass ClassifyCutout(bool main_depth, bool writes_colour, bool main_colour, bool collector) {
  if (!writes_colour) return main_depth ? CutoutPass::kPrePass : CutoutPass::kShadow;
  if (!main_depth || !main_colour) return CutoutPass::kElsewhere;
  return collector ? CutoutPass::kPrePassColour : CutoutPass::kColour;
}

enum class CutoutLeaveOut : uint8_t { kNone, kPrePass, kColour, kShadows };

inline CutoutLeaveOut ParseCutoutLeaveOut(std::string_view text) {
  if (text == "prepass") return CutoutLeaveOut::kPrePass;
  if (text == "colour") return CutoutLeaveOut::kColour;
  if (text == "shadows") return CutoutLeaveOut::kShadows;
  return CutoutLeaveOut::kNone;
}

// late_depth by itself is for Intel Arc under Direct3D 12. There the pre-pass leaves depth at
// pixels the colour pass then drops, which stay the shadow collector's pale colour by day and the
// clear colour at night: white and black specks around leaves and fences. At night the pre-pass
// writes no depth at all. By day the shadow collector needs it, to keep the nearest leaf's shadow, so
// there the depth stays until the collector is done and is cleared before the colour pass.
enum class CutoutFix : uint8_t { kAuto, kOn, kOff };

inline CutoutFix ParseCutoutFix(std::string_view text) {
  if (text == "on") return CutoutFix::kOn;
  if (text == "off") return CutoutFix::kOff;
  return CutoutFix::kAuto;
}

constexpr bool FixesCutouts(CutoutFix mode, bool d3d12, bool intel_arc) {
  return mode == CutoutFix::kOn || (mode == CutoutFix::kAuto && d3d12 && intel_arc);
}

// Written once at start, before the render thread reads it.
inline bool g_d3d12_intel_arc = false;

// What happens to one cut-out draw under the two switches.
struct CutoutAction {
  bool leave_out = false;
  bool depth_off = false;  // drawn, writing no depth
  bool depth_on = false;   // drawn, writing depth whatever the game asked
  bool clear_after = false;  // drawn as it is; the depth it leaves is cleared before the colour pass
  bool operator==(const CutoutAction&) const = default;
};

// late_depth keeps the pre-pass's depth from the colour pass. A night pre-pass writes nothing but
// depth, so it then has nothing left to do and is left out, unless it writes stencil. The day one is
// drawn as the game asks and its depth cleared afterwards (ClearsPrePassDepth). prepass_left_out says
// an earlier draw of this frame lost its depth in one of these ways, so the colour pass has to write it.
constexpr CutoutAction ActOnCutout(CutoutLeaveOut mode, bool late_depth, CutoutPass pass, bool depth_tested,
                                   bool blended, bool stencil, bool prepass_left_out) {
  CutoutAction a;
  switch (pass) {
    case CutoutPass::kShadow:
      a.leave_out = mode == CutoutLeaveOut::kShadows;
      break;
    case CutoutPass::kPrePass:
      a.leave_out = mode == CutoutLeaveOut::kPrePass || (late_depth && !stencil);
      a.depth_off = !a.leave_out && late_depth;
      break;
    case CutoutPass::kPrePassColour:
      a.clear_after = late_depth;
      break;
    case CutoutPass::kColour:
      a.leave_out = mode == CutoutLeaveOut::kColour;
      a.depth_on = !a.leave_out && prepass_left_out && depth_tested && !blended;
      break;
    case CutoutPass::kElsewhere:
      break;
  }
  return a;
}

// Whether the main depth is cleared at a resolve. The game copies the collected shadows out of the
// main colour and clears the colour for the colour pass in the same call, and leaves the depth: that
// call is where a day pre-pass's depth goes. Stencil is not touched.
constexpr bool ClearsPrePassDepth(bool owed, bool cleared_main_colour) { return owed && cleared_main_colour; }

// The state a cut-out draw is drawn with, as the game set it.
struct CutoutClass {
  uint8_t targets = 0;       // colour targets bound
  uint8_t mask = 0;          // colour 0's write mask
  uint8_t depth_func = 0;    // the guest's compare function
  uint8_t clears = 0;        // main colour clears earlier in the frame, at most 3
  bool main_depth = false, depth_tested = false, depth_write = false, stencil = false;
  bool blended = false, tested = false, to_coverage = false, dithered = false, cuts = false;
  bool collector = false, main_colour = false;
  uint8_t format = 0;  // colour 0's guest format

  constexpr uint32_t Pack() const {
    return uint32_t(targets & 7u) | uint32_t(mask & 15u) << 3 | uint32_t(depth_func & 7u) << 7 |
           uint32_t(clears & 3u) << 10 | uint32_t(main_depth) << 12 | uint32_t(depth_tested) << 13 |
           uint32_t(depth_write) << 14 | uint32_t(stencil) << 15 | uint32_t(blended) << 16 | uint32_t(tested) << 17 |
           uint32_t(to_coverage) << 18 | uint32_t(dithered) << 19 | uint32_t(cuts) << 20 | uint32_t(collector) << 21 |
           uint32_t(main_colour) << 22 | uint32_t(format & 15u) << 23;
  }
};

// One frame's cut-out draws by class, in the order each class first appeared.
struct CutoutPasses {
  static constexpr size_t kMost = 32;
  struct Row {
    uint32_t key = 0, draws = 0, left_out = 0, depth_off = 0, depth_on = 0;
  };
  Row rows[kMost] = {};
  uint32_t used = 0, beyond = 0;

  void Add(const CutoutClass& c, const CutoutAction& act) {
    const uint32_t key = c.Pack();
    uint32_t i = 0;
    while (i < used && rows[i].key != key) ++i;
    if (i == used) {
      if (used == kMost) {
        ++beyond;
        return;
      }
      rows[used++].key = key;
    }
    ++rows[i].draws;
    rows[i].left_out += act.leave_out;
    rows[i].depth_off += act.depth_off;
    rows[i].depth_on += act.depth_on;
  }

  // Which classes there are, without their counts.
  std::string Classes() const {
    std::string s;
    for (uint32_t i = 0; i < used; ++i) s += std::to_string(rows[i].key) + ' ';
    return s;
  }

  std::string Describe() const {
    static constexpr const char* kFunc[8] = {"never", "<", "=", "<=", ">", "!=", ">=", "always"};
    std::string s;
    for (uint32_t i = 0; i < used; ++i) {
      const uint32_t k = rows[i].key;
      const auto bit = [k](int at) { return (k >> at & 1u) != 0; };
      if (i) s += "; ";
      s += std::to_string(rows[i].draws) + " (" + std::to_string(rows[i].left_out) + " left out, " + std::to_string(rows[i].depth_off) + " depth off, " +
           std::to_string(rows[i].depth_on) + " depth on): ";
      s += bit(12) ? "main depth" : "other depth";
      s += ", " + std::to_string(k & 7u) + " colour targets, mask " + std::to_string(k >> 3 & 15u);
      s += bit(13) ? std::string(", depth ") + kFunc[k >> 7 & 7u] + (bit(14) ? " written" : " read") : ", no depth test";
      if (bit(15)) s += ", stencil";
      if (bit(16)) s += ", blended";
      if (bit(17)) s += ", alpha test";
      if (bit(18)) s += bit(19) ? ", coverage dithered" : ", coverage solid";
      if (!bit(20)) s += ", shader cannot discard";
      if (bit(21)) s += ", shadow collector shader";
      if (k & 7u) s += std::string(bit(22) ? ", main picture" : ", other colour target") + ", format " + std::to_string(k >> 23 & 15u);
      s += ", after " + std::to_string(k >> 10 & 3u) + " colour clears";
    }
    if (beyond) s += "; " + std::to_string(beyond) + " draws of further classes";
    return s;
  }
};

// One frame's cut-out draws.
struct CutoutCounts {
  uint32_t variant = 0, no_variant = 0;  // with and without the pixel shader that can discard
  uint32_t colour = 0, depth_only = 0;   // with and without colour writes
  uint32_t by_test = 0, by_coverage = 0;  // the alpha test, or alpha to coverage alone

  void Add(bool test, bool to_coverage, bool has_variant, bool writes_colour) {
    if (!test && !to_coverage) return;
    ++(has_variant ? variant : no_variant);
    ++(writes_colour ? colour : depth_only);
    ++(test ? by_test : by_coverage);
  }
  bool operator==(const CutoutCounts&) const = default;
};

// When the cut-out line is logged: once the player has driven for a few seconds, and again when
// what it reports about the setup changes, never more often than every few seconds.
class CutoutReport {
 public:
  static constexpr double kAfterDriving = 5.0;
  static constexpr double kApart = 10.0;

  bool Due(double now, bool driving, const std::string& setup) {
    if (!driving) {
      if (!logged_) driving_since_ = -1.0;
      return false;
    }
    if (driving_since_ < 0.0) driving_since_ = now;
    if (!logged_) {
      if (now - driving_since_ < kAfterDriving) return false;
    } else if (setup == setup_ || now - logged_at_ < kApart) {
      return false;
    }
    logged_ = true;
    logged_at_ = now;
    setup_ = setup;
    return true;
  }

 private:
  double driving_since_ = -1.0, logged_at_ = 0.0;
  bool logged_ = false;
  std::string setup_;
};

}  // namespace mcla::gpu::compat
