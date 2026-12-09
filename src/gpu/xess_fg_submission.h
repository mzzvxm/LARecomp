#pragma once

#include <cstdint>
#include <initializer_list>

#include "latency_frame_ids.h"

namespace mcla::gpu {

// The SDK records resource copies before the command list is submitted.
enum class XessFgResource : uint8_t { kDepth, kMotion, kHudless, kUi, kBackBuffer };

// One instance belongs to one proxy. The caller serializes it with the proxy's
// present and teardown. A submitted token is consumed at most once.
class XessFgSubmission {
 public:
  template <typename Api>
  bool Prepare(latency::FrameId id, bool complete, Api& api) {
    pending_ = {};
    if (failed_ || lost_ || !id || !complete) return false;
    const uint32_t sdk_id = latency::XellFrameId(id);
    if (!api.Constants(sdk_id)) return Fail();
    for (auto resource : {XessFgResource::kDepth, XessFgResource::kMotion,
                          XessFgResource::kHudless, XessFgResource::kUi,
                          XessFgResource::kBackBuffer}) {
      if (!api.Resource(sdk_id, resource)) return Fail();
    }
    pending_ = id;
    return true;
  }

  // The caller reports device loss before any further SDK call. latency_ready
  // requires XeLL enabled and every other latency reducer off.
  // False means this present must not generate. If disabling failed, failed()
  // tells the caller to retire the proxy before presenting through it again.
  template <typename Api>
  bool BeforePresent(latency::FrameId id, bool latency_ready, Api& api) {
    if (lost_) return false;
    const bool generate = !failed_ && latency_ready && id && pending_ == id;
    pending_ = {};
    if (generate != enabled_) {
      if (!api.Enable(generate)) return Fail();
      enabled_ = generate;
    }
    if (!generate) return false;
    if (!api.PresentId(latency::XellFrameId(id))) {
      failed_ = true;
      return false;
    }
    return true;
  }

  void DeviceLost() { lost_ = failed_ = true; pending_ = {}; }
  bool failed() const { return failed_; }
  bool enabled() const { return enabled_; }

 private:
  bool Fail() { failed_ = true; pending_ = {}; return false; }
  latency::FrameId pending_;
  bool enabled_ = false;
  bool failed_ = false;
  bool lost_ = false;
};

}  // namespace mcla::gpu
