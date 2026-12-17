#pragma once
// ===========================================================================
// MCLA GPU renderer -- GPU time per pass
// ===========================================================================
// A measurement, off unless
// mcla_gpu_pass_timing is set: a timestamp at every pass boundary of a frame --
// the draws changing target (Scene), a resolve's copy (ResolveCache), a clear,
// the end-of-frame copies, the present pass and the overlay -- each with a
// label: the EDRAM target ("1280 2x k_2_10_10_10_FLOAT@1024 / kD24FS8@0"), or
// "resolve <source> -> <destination>", "clear", "present", "overlay". A mark's
// duration runs to the next mark and is summed under its label; the report
// lists the labels by cost, per frame, against the whole frame.
//
// One query pool per frame slot, read once the slot's fence has been waited
// (the GpuTiming rule, timing.h). Every query of the pool is written every
// frame: Plume's Vulkan queryResults reads the whole pool without waiting, and
// one query never written fails it (VK_NOT_READY) -- so CompleteFrame writes
// the unused rest back to back. A frame with more marks than the pool loses
// the extra ones (counted, logged once) and the pools grow at the next frame
// of each slot.
//
// Threading: render thread only, after Initialize.
// ===========================================================================

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <plume_render_interface.h>

#include "frame.h"
#if defined(LARECOMP_GPU_HAS_METAL)
#include "metal_timestamp.h"
#endif

namespace mcla::gpu {

class Device;

class PassTiming {
 public:
  PassTiming() = default;
  ~PassTiming();
  PassTiming(const PassTiming&) = delete;
  PassTiming& operator=(const PassTiming&) = delete;

  // Off unless `enabled`; without timestamps it says so and stays off.
  void Initialize(Device& device, bool enabled);
  void Shutdown();

  bool enabled() const { return enabled_; }
  bool records_labels() const { return enabled_ || crash_labels_; }

  // Outside any render pass, on a freshly opened list for `slot`: harvests the
  // slot's previous frame, resets the pool, marks the frame start.
  void BeginFrame(plume::RenderCommandList* list, uint32_t slot, uint64_t frame);
  // A pass boundary on the frame being recorded: what follows is `label`.
  void Mark(plume::RenderCommandList* list, std::string_view label);
  // Carry an open pass into the next command list of the same frame.
  void ResumeList(plume::RenderCommandList* list);
  // Outside any render pass, before the frame's last list is submitted: the
  // frame end, then the rest of the pool.
  void CompleteFrame(plume::RenderCommandList* list, uint32_t slot);
  // After FrameRing::Submit executed the list.
  void OnSubmitted(uint32_t slot);

  // The labels by GPU time per frame since the last call, then a new window.
  std::string TakeSummary();
  // The milliseconds a frame spends under `label` over the window so far (0: no such label, or no frame measured yet). Render thread. The probe update's census line reads its two labels with it.
  double LabelMsPerFrame(std::string_view label) const;

  // The passes of the frames whose command lists may still have been on the GPU, in the order
  // they were recorded -- the oldest frame in flight first, the frame being recorded last: what
  // the crash report lists when the device is lost (Renderer::ReportDeviceLost). Pass timing
  // and crash diagnostics both retain labels. A frame lists its marks as they
  // were written, so the GPU's own position in it is unknown; the last label is the newest pass
  // of that frame. Render thread.
  struct RecordedFrame {
    uint32_t slot = 0;
    bool open = false;  // the frame that was being recorded (the others were submitted)
    std::vector<std::string> labels;
  };
  std::vector<RecordedFrame> RecordedFrames() const;

 private:
  bool Grow(Device& device, uint32_t marks);
  void Harvest(uint32_t slot);
  uint16_t Intern(std::string_view label);
  void Write(plume::RenderCommandList* list, uint16_t label);

  Device* device_ = nullptr;
  bool enabled_ = false;
  bool crash_labels_ = false;
  bool dred_markers_ = false;
  uint16_t last_marker_id_ = 0;
  uint32_t wanted_ = 0;  // queries the next pools need (more after an overflow)
  std::unique_ptr<plume::RenderQueryPool> pools_[kFramesInFlight];
  std::vector<uint16_t> labels_[kFramesInFlight];  // label of each query written
  bool pending_[kFramesInFlight] = {};
#if defined(LARECOMP_GPU_HAS_METAL)
  metal_timestamp::Sample metal_clock_[kFramesInFlight]{};
  uint64_t metal_frame_[kFramesInFlight]{};
#endif
  uint32_t slot_ = 0;
  bool open_ = false;

  std::unordered_map<std::string, uint16_t> ids_;
  std::vector<std::string> names_;
  std::vector<uint64_t> label_ns_;
  std::vector<uint64_t> car_body_shadow_ns_;
  std::vector<uint64_t> frame_samples_ns_;
  struct PassSamples {
    uint16_t label;
    uint64_t frame_ns = 0;
    std::vector<uint64_t> samples;
  };
  std::vector<PassSamples> rt_samples_;
  std::vector<int32_t> sample_indices_;
  uint64_t frame_ns_ = 0;
  uint64_t frames_ = 0;
  uint64_t discarded_ = 0;
  uint64_t lost_marks_ = 0;
  uint32_t max_marks_ = 0;
  bool reported_overflow_ = false;
};

}  // namespace mcla::gpu
