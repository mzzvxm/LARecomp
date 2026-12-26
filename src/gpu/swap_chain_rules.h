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

// Plume's Vulkan chain object is made even when its constructor could not finish (plume_vulkan.cpp,
// VulkanSwapChain::VulkanSwapChain): it prints the reason on stderr and returns early, and the caller
// still gets a non-null chain. The early returns leave two kinds of unusable chain:
//   * no surface: the window system gave none (SDL says why), so the surface stays null;
//   * a surface but no format: querying present support failed, the queue cannot present, no known
//     alpha mode is supported, or the surface lists no format of the requested kind. The format picked
//     at the end of the constructor is still VK_FORMAT_UNDEFINED.
// The first resize would hand either chain to the driver, so both are refused before any back buffer
// is made. A chain whose constructor finished has a surface and a picked format. Direct3D 12 and Metal
// chains hold no separate surface and no picked format: a failed one is already null.
constexpr bool SwapChainUnusable(bool vulkan, bool surface_is_null, bool format_is_undefined) {
  return vulkan && (surface_is_null || format_is_undefined);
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

// Back buffers to ask a chain for: one more than the frames in flight, and one more again when two are
// held at once (frame generation on a present queue that is the render queue, frame_generation.h).
constexpr uint32_t SwapChainBuffers(uint32_t frames_in_flight, bool holds_two_at_once) {
  return frames_in_flight + (holds_two_at_once ? 2 : 1);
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
