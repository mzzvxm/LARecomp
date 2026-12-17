#pragma once

#include <cstdint>

namespace mcla::gpu {

// Values are in the active backend's representation. Both states describe the same surface.
struct SwapChainState {
  uint32_t width;
  uint32_t height;
  uint32_t format;
  uint32_t color_space;
  uint32_t buffer_count;
  uint32_t present_mode;
  uint32_t flags;

  constexpr bool operator==(const SwapChainState&) const = default;
};

constexpr bool ShouldRebuildSwapChain(const SwapChainState& current, const SwapChainState& requested,
                                      bool needs_recovery) {
  return needs_recovery || current != requested;
}

// Plume's Vulkan chain object is made even when the window gave it no surface (SDL says why on stderr and
// the chain keeps a null surface), and the first resize then hands that null surface to the driver. Such a
// chain is refused before any back buffer is made. Direct3D 12 and Metal chains hold no separate surface:
// a failed one is already null.
constexpr bool SwapChainSurfaceMissing(bool vulkan, bool surface_is_null) {
  return vulkan && surface_is_null;
}

// A missing chain owns this boundary even if recovery is deferred or succeeds.
template <class Lost, class Recover, class ApplyHdr, class ApplyFrameGeneration>
bool ApplySwapChainBoundary(Lost lost, Recover recover, ApplyHdr apply_hdr,
                            ApplyFrameGeneration apply_frame_generation) {
  if (lost()) return recover();
  const bool hdr_changed = apply_hdr();
  const bool frame_generation_changed = !lost() && apply_frame_generation();
  return hdr_changed || frame_generation_changed;
}

constexpr bool StartsSwapChainBoundaryAtPresent(bool frame_open, bool guest_present) {
  return !frame_open && guest_present;
}

template <class CreateProxy, class RetireProxy, class CreatePlain>
auto CreateSwapChainWithFallback(CreateProxy create_proxy, RetireProxy retire_proxy, CreatePlain create_plain) {
  auto chain = create_proxy();
  if (chain || !retire_proxy()) return chain;
  return create_plain();
}

}  // namespace mcla::gpu
