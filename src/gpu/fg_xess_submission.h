#pragma once

#include <cstdint>
#include <initializer_list>
#include <utility>

#include "latency_frame_ids.h"

namespace mcla::gpu {

// The SDK records resource copies before the command list is submitted.
enum class XessFgResource : uint8_t { kDepth, kMotion, kHudless, kUi, kBackBuffer };

// One instance belongs to one proxy. The caller serializes it with the proxy's
// present and teardown. A submitted token is consumed at most once.
class XessFgSubmission {
 public:
  template <typename Api>
  bool Prepare(latency::FrameId id, bool complete, Api& api, uint64_t reset_token = 0) {
    pending_ = {};
    pending_reset_ = 0;
    if (failed_ || lost_ || !id || !complete) return false;
    const uint32_t sdk_id = latency::XellFrameId(id);
    if (!api.Constants(sdk_id)) return Fail();
    if (Warning(api)) return false;
    for (auto resource : {XessFgResource::kDepth, XessFgResource::kMotion,
                          XessFgResource::kHudless, XessFgResource::kUi,
                          XessFgResource::kBackBuffer}) {
      if (!api.Resource(sdk_id, resource)) return Fail();
      if (Warning(api)) return false;
    }
    pending_ = id;
    pending_reset_ = reset_token;
    return true;
  }

  // The caller reports device loss before any further SDK call. latency_ready
  // requires XeLL enabled and every other latency reducer off.
  // False means this present must not generate. A failed disable or present ID
  // requires the caller to retire the proxy before presenting through it again.
  template <typename Api>
  bool BeforePresent(latency::FrameId id, bool latency_ready, Api& api) {
    present_reset_ = 0;
    if (lost_) return false;
    const bool generate = !failed_ && latency_ready && id && pending_ == id;
    pending_ = {};
    const uint64_t reset = std::exchange(pending_reset_, 0);
    if (generate != enabled_) {
      if (!api.Enable(generate)) return Fail();
      enabled_ = generate;
      if (generate && Warning(api)) {
        if (!api.Enable(false)) return Fail();
        enabled_ = false;
        return false;
      }
    }
    if (!generate) return false;
    if (!api.PresentId(latency::XellFrameId(id))) {
      failed_ = true;
      return false;
    }
    if (Warning(api)) {
      if (!api.Enable(false)) return Fail();
      enabled_ = false;
      return false;
    }
    present_reset_ = reset;
    return true;
  }

  uint64_t TakePresentReset() { return std::exchange(present_reset_, 0); }
  void DeviceLost() { lost_ = failed_ = true; pending_ = {}; pending_reset_ = present_reset_ = 0; }
  bool failed() const { return failed_; }
  bool enabled() const { return enabled_; }

 private:
  template <typename Api> static bool Warning(const Api& api) {
    if constexpr (requires { api.Warning(); }) return api.Warning();
    return false;
  }
  bool Fail() { failed_ = true; pending_ = {}; return false; }
  latency::FrameId pending_;
  uint64_t pending_reset_ = 0, present_reset_ = 0;
  bool enabled_ = false;
  bool failed_ = false;
  bool lost_ = false;
};

}  // namespace mcla::gpu
