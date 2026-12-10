#pragma once

#include <cstdint>
#include <memory>

#include "denoiser_reference_request.h"
#include "gi_pixel.h"

namespace mcla::gpu {

class CityHitScene;

namespace denoiser_reference {

class Pass {
 public:
  Pass(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes, const CarRtScene& cars);
  ~Pass();
  void BindLiveProbes(plume::RenderBuffer& rows, uint64_t frame);
  void Record(plume::RenderCommandList& list, const GiPixel::Inputs& in, const gi_pixel::Push& push,
              uint32_t width, uint32_t height, const HostImage& signal, const GiField& field,
              const RtWorldFrame& world, const CityHitScene& hit, plume::RenderBuffer& rows);
  void BeginApply(plume::RenderCommandList& list, plume::RenderTexture& texture, plume::RenderFormat format,
                  plume::RenderTextureLayout layout, uint32_t width, uint32_t height, uint32_t scale,
                  uint32_t samples, uint64_t frame, bool composite = false);
  void EndApply(plume::RenderCommandList& list, const denoiser::Plan& plan, const denoiser::Outcome& outcome);
  void Present(uint64_t tag);

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace denoiser_reference
}  // namespace mcla::gpu
