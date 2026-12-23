#pragma once
// ===========================================================================
// MCLA GPU renderer -- volumetric cloud noise textures (2D + 2D tile atlases)
// ===========================================================================
// Uploads the 6 RealityFX cloud noise textures into BindlessHeap as standard
// 2D textures (zero 3D descriptors, identical on D3D12, Vulkan, Metal, Android).
// Decompresses from embedded zstd data (clouds_textures_data.h) with optional
// loose .dds overrides in <exe>/assets/clouds/.

#include <array>
#include <cstdint>
#include <memory>

#include <plume_render_interface.h>

#include "descriptors.h"

namespace mcla::gpu {

class BindlessHeap;
class Device;
class FrameRing;
class UploadRing;

struct CloudNoiseSlots {
  uint32_t noise_2d = kInvalidBindlessSlot;        // 512x512 RGBA8 (noise.dds)
  uint32_t curl_2d = kInvalidBindlessSlot;         // 32x1024 RGBA8 (curlnoise.dds)
  uint32_t cloud_types_2d = kInvalidBindlessSlot;  // 128x128 RGBA8 (cloudtypes.dds)
  uint32_t worley_bubbly = kInvalidBindlessSlot;   // 512x512 R8    (64x64x64 -> 8x8 tile atlas)
  uint32_t worley_swirley = kInvalidBindlessSlot;  // 512x512 R8    (64x64x64 -> 8x8 tile atlas)
  uint32_t worley_noise = kInvalidBindlessSlot;    // 512x512 RGBA8 (64x64x64 -> 8x8 tile atlas)

  bool Ready() const {
    return noise_2d != kInvalidBindlessSlot && curl_2d != kInvalidBindlessSlot &&
           cloud_types_2d != kInvalidBindlessSlot && worley_bubbly != kInvalidBindlessSlot &&
           worley_swirley != kInvalidBindlessSlot && worley_noise != kInvalidBindlessSlot;
  }
};

class CloudNoiseTextures {
 public:
  CloudNoiseTextures() = default;
  ~CloudNoiseTextures();
  CloudNoiseTextures(const CloudNoiseTextures&) = delete;
  CloudNoiseTextures& operator=(const CloudNoiseTextures&) = delete;

  // Uploads all 6 textures on the first call (returns true once ready).
  bool EnsureUploaded(Device& device, FrameRing& frames, BindlessHeap& heap, UploadRing& upload,
                      uint32_t frame_slot, plume::RenderCommandList* list);

  void Shutdown(BindlessHeap* heap, FrameRing* frames);

  const CloudNoiseSlots& slots() const { return slots_; }
  uint64_t HeldBytes() const { return held_bytes_; }

 private:
  struct Entry {
    std::unique_ptr<plume::RenderTexture> texture;
    std::unique_ptr<plume::RenderTextureView> view;
    uint32_t slot = kInvalidBindlessSlot;
  };

  std::array<Entry, 6> entries_{};
  CloudNoiseSlots slots_{};
  bool failed_ = false;
  uint64_t held_bytes_ = 0;
};

}  // namespace mcla::gpu
