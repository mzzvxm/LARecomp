#pragma once

#include <functional>

#include "host_passes.h"
#include "fg_xess_frame_rules.h"

namespace mcla::gpu {

class Device;
class FrameLayers;
class FrameRing;
class PresentPass;
class TemporalSystem;

class XessFrameInputs {
 public:
  enum class SkipReason { kAnchor, kView, kMotionMissing, kMotionStale, kMotionSize, kLayers,
                          kRamp, kPicture, kEmptyFit, kAllocation, kFitMismatch, kIdle,
                          kCapture, kDebugView, kCount };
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

  // `over_ui` draws what the back buffer has on top of the game (our overlay), into the UI layer; empty when there is none.
  void Record(plume::RenderCommandList* list, FrameRing& frames, HostPasses& passes,
              FrameLayers& layers, PresentPass& present, const TemporalSystem& temporal,
              XessExtent output, plume::RenderFormat format, bool hdr, const std::function<void()>& over_ui);
  const Frame& current() const { return current_; }
  void Skip(SkipReason reason);
  void DumpIfRequested(plume::RenderCommandList* list, Device& device, FrameRing& frames);
  void LogSummary();
  void Release(HostPasses& passes, FrameRing& frames);

 private:
  HostImage hudless_, ui_;
  std::unique_ptr<plume::RenderShader> ui_shader_;
  std::unique_ptr<plume::RenderPipeline> ui_pipeline_;
  Frame current_;
  XessInputHistory history_;
  XessGeometry logged_;
  uint64_t attempts_ = 0;
  uint64_t prepared_ = 0;
  bool dumped_ = false;
  std::array<uint64_t, static_cast<size_t>(SkipReason::kCount)> skipped_{};
};

}  // namespace mcla::gpu
