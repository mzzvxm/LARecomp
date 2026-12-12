#pragma once

#include "document.h"
#include "gpu/latency_xell_status.h"
#include "gpu/gpu.h"

namespace larecomp::machine {

inline void SetXessSrCapabilityFacts(GpuFacts& out, const mcla::gpu::UpscalerAvailability& upscalers) {
  using namespace mcla::gpu;
  if (upscalers.xess_probe_enabled && upscalers.xess_probed) {
    out.xess = upscalers.CanRun(Upscaler::kXeSS);
    const char* reason = XeSSSrReasonText(upscalers.xess_reason);
    out.xess_reason = *reason ? std::optional{std::string(reason)} : std::nullopt;
  } else {
    out.xess.reset();
    out.xess_reason.reset();
  }
}

inline void SetXessFgCapabilityFacts(GpuFacts& out, const mcla::gpu::XessFgAvailability& fg) {
  using namespace mcla::gpu;
  const auto capability = XessProbedCapability(fg);
  const bool known = capability != XessFgReason::kUnknown && capability != XessFgReason::kProbing && capability != XessFgReason::kNeedsWindow;
  out.xess_fg = known ? std::optional{capability == XessFgReason::kReady} : std::nullopt;
  const char* reason = XessFgReasonText(capability);
  out.xess_fg_reason = *reason ? std::optional{std::string(reason)} : std::nullopt;
  out.xess_fg_maximum = fg.maximum ? std::optional{uint32_t(fg.maximum)} : std::nullopt;
  out.xess_fg_device_maximum = fg.device_max ? std::optional{uint32_t(fg.device_max)} : std::nullopt;
}

inline void SetXellCapabilityFacts(GpuFacts& out, const mcla::gpu::latency::XellAvailability& xell) {
  using namespace mcla::gpu::latency;
  const auto probe = XellCapabilityReason(xell.probe_reason);
  const bool known = probe != XellReason::kUnknown && probe != XellReason::kPending && probe != XellReason::kNeedsWindow;
  out.xell = known ? std::optional{probe == XellReason::kReady} : std::nullopt;
  const char* reason = XellReasonText(probe);
  out.xell_reason = *reason ? std::optional{std::string(reason)} : std::nullopt;
  out.xell_listed = probe == XellReason::kUnknown ? std::nullopt :
                    std::optional{XellStandaloneListed(probe)};
  out.xell_fg = xell.fg_capability;
  out.xell_display_same = xell.display_same;
}

// A headless device cannot establish display or swap-chain eligibility.
inline void SetHeadlessXessWindowFacts(GpuFacts& out) {
  using namespace mcla::gpu;
  SetXessFgCapabilityFacts(out, {.reason = XessFgReason::kNeedsWindow});
  SetXellCapabilityFacts(out, {.reason = latency::XellReason::kNeedsWindow,
                               .probe_reason = latency::XellReason::kNeedsWindow});
}

}  // namespace larecomp::machine
