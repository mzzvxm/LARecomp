#pragma once

#include "host_passes.h"
#include "xess_frame_rules.h"

namespace mcla::gpu {

class FrameLayers;
class FrameRing;
class PresentPass;
class TemporalSystem;

class XessFrameInputs {
 public:
  struct Frame {
    XessGeometry geometry;
    const HostImage* depth = nullptr;
    const HostImage* motion = nullptr;
    const HostImage* hudless = nullptr;
    const HostImage* ui = nullptr;
    std::array<float, 16> view{}, projection{};
    float jitter[2] = {};
    bool reset = true;
  };

  void Record(plume::RenderCommandList* list, FrameRing& frames, HostPasses& passes,
              FrameLayers& layers, PresentPass& present, const TemporalSystem& temporal,
              XessExtent output, plume::RenderFormat format, bool hdr);
  const Frame& current() const { return current_; }
  void Skip() { current_ = {}; history_ = {}; }
  void Release(HostPasses& passes, FrameRing& frames);

 private:
  HostImage hudless_, ui_;
  std::unique_ptr<plume::RenderShader> ui_shader_;
  std::unique_ptr<plume::RenderPipeline> ui_pipeline_;
  Frame current_;
  XessInputHistory history_;
  XessGeometry logged_;
};

}  // namespace mcla::gpu
