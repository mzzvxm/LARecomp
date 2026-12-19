#pragma once

#include <cstdint>
#include <limits>

namespace mcla::gpu::output_memory {

// Admission estimate, not a guarantee: guest-keyed target and resolve caches
// vary, and MetalFX does not report a bound on its private allocations.
struct Request {
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  uint32_t scene_width = 0;
  uint32_t scene_height = 0;
  uint32_t scene_samples = 1;
  uint32_t present_pairs = 0;
  bool upscaler = false;
  bool frame_generation = false;
  // A present pair follows the whole swap-chain window, which can be wider
  // than its 16:9 game output. Zero means the output size.
  uint32_t present_width = 0;
  uint32_t present_height = 0;
};

constexpr uint64_t Add(uint64_t a, uint64_t b) {
  constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
  return a > kMax - b ? kMax : a + b;
}

constexpr uint64_t Mul(uint64_t a, uint64_t b) {
  constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
  return b && a > kMax / b ? kMax : a * b;
}

struct Estimate {
  bool valid = false;
  uint64_t edram = 0;
  uint64_t resolves = 0;
  uint64_t layers = 0;
  uint64_t presentation = 0;
  uint64_t upscaler = 0;
  uint64_t generation = 0;

  constexpr uint64_t total() const {
    const uint64_t bytes = Add(Add(Add(edram, resolves), Add(layers, presentation)),
                               Add(upscaler, generation));
    // WARP's largest measured alignment overhead was 0.14815% at 4K.
    // Round up to 15 basis points, including on small individual estimates.
    return Add(bytes, Add(Mul(bytes / 10000, 15),
                          (bytes % 10000 * 15 + 9999) / 10000));
  }
};

constexpr Estimate EstimateFor(const Request& r) {
  const uint64_t output = Mul(r.output_width, r.output_height);
  const uint64_t scene = Mul(r.scene_width, r.scene_height);
  const uint64_t present = r.present_width && r.present_height
                               ? Mul(r.present_width, r.present_height) : output;
  const uint64_t samples = r.scene_samples ? r.scene_samples : 1;
  Estimate e;
  e.valid = output != 0 && scene != 0 && (!r.frame_generation || r.present_pairs != 0) &&
            ((r.present_width == 0) == (r.present_height == 0));
  // edram.cpp: guest-keyed screen, map and scene targets; their counts vary.
  e.edram = Add(Mul(output, 7 * 8 + 5 * 4 * 4), Mul(scene, Mul(4 * 8, samples)));
  // resolve_framebuffer.cpp: guest-keyed products can have multiple mips.
  e.resolves = Mul(output, 6 * 8);
  // frame_layers_images.cpp: two 8-bit layers; composed present: one 64-bit image.
  e.layers = Mul(output, 2 * 4 + 8);
  // hdr_tonemap.cpp: float scene; present.cpp: float gamma image and up to
  // six float FSR1 intermediates. Some of these paths are mutually exclusive.
  e.presentation = Mul(output, 8 + 16 + 6 * 8);
  if (r.upscaler) {
    // temporal_output.cpp: 64-bit output; temporal_metal.mm: private history.
    // temporal_mv.cpp: two depth images and motion. upscaler_masks.cpp:
    // two masks (up to R16) and two RGBA8 coverage images with scene MSAA.
    e.upscaler = Add(Mul(output, 8 + 64),
                     Mul(scene, Add(2 * 4 + 4 + 2 * 2, Mul(2 * 4, samples))));
  }
  if (r.frame_generation) {
    // frame_generation_slot.cpp: two present images per slot and three work
    // images; frame_generation_metal.mm: unreported MetalFX interpolator history.
    e.generation = Add(Mul(present, Mul(r.present_pairs, 2 * 8)),
                       Mul(output, 3 * 8 + 64));
  }
  return e;
}

// Leave one tenth of the reported working set unused. Used includes the
// existing images, so a resize reserves the replacements alongside them.
// An unavailable budget cannot prove that a larger output fits.
constexpr bool Fits(uint64_t used, uint64_t budget, const Estimate& estimate) {
  if (!budget || !estimate.valid) return false;
  const uint64_t ceiling = budget - budget / 10 - (budget % 10 != 0);
  return used <= ceiling && estimate.total() <= ceiling - used;
}

}  // namespace mcla::gpu::output_memory
