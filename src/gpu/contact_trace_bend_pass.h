#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include <plume_render_interface.h>
#include "contact_trace_bend.h"
#include "host_passes.h"

namespace mcla::gpu {
class Device;
class FrameRing;
class PassTiming;

// Screen-space sun visibility, fed by a full-size linear depth image.
class ContactBendPass {
 public:
  bool Initialize(Device& device, FrameRing& frames, HostPasses& passes, bool listed_at_start);
  void Release();
  void Shutdown();
  const HostImage* Record(plume::RenderCommandList* list, PassTiming& timing,
                          const HostImage& linear, const float projection[4],
                          const std::array<float, 4>& light, unsigned samples, contact_bend::Tuning tuning);

 private:
  bool Ensure(const HostImage& linear);
  plume::RenderPipeline* Pipeline(unsigned variant);
  void RetireSets();

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  HostPasses* passes_ = nullptr;
  plume::RenderDescriptorSetBuilder prepare_set_builder_;
  plume::RenderDescriptorSetBuilder shadow_set_builder_;
  std::unique_ptr<plume::RenderPipelineLayout> prepare_layout_, shadow_layout_;
  std::unique_ptr<plume::RenderDescriptorSet> prepare_set_, shadow_set_, resolve_set_;
  std::unique_ptr<plume::RenderSampler> border_sampler_;
  std::array<std::unique_ptr<plume::RenderShader>, 8> shaders_;
  std::array<std::unique_ptr<plume::RenderPipeline>, 8> pipelines_;
  std::array<bool, 8> listed_{};
  std::array<bool, 8> failed_{};
  HostImage depth_, atomic_shadow_, shadow_;
  uint64_t linear_serial_ = 0;
};
}  // namespace mcla::gpu
