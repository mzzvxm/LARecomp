#pragma once

#include <cstdint>
#include <string_view>

namespace mcla::gpu {

enum class PresentOutput : uint8_t { kSdr, kSdrRgb10, kSdrPaperWhite, kNativeHdr };

constexpr bool UsesHdr10(PresentOutput output) {
  return output == PresentOutput::kSdrPaperWhite || output == PresentOutput::kNativeHdr;
}

constexpr bool UsesSdrTransport(PresentOutput output) {
  return output == PresentOutput::kSdrRgb10 || output == PresentOutput::kSdrPaperWhite;
}

constexpr bool RecordParkRefusal(PresentOutput previous, PresentOutput desired) {
  return UsesSdrTransport(previous) || UsesSdrTransport(desired);
}

constexpr bool SharesHdr10SwapChain(PresentOutput current, PresentOutput requested) {
  return current != requested && UsesHdr10(current) && UsesHdr10(requested);
}

constexpr bool UsesNativeHdr(PresentOutput output) {
  return output == PresentOutput::kNativeHdr;
}

constexpr bool SdrTransportEligible(bool windows_nvidia_vulkan, bool windowed,
                                    std::string_view mode) {
  return windows_nvidia_vulkan && windowed && mode == "auto";
}

constexpr bool ValidDesktopSdrWhite(float nits) {
  return nits > 0.0f && nits <= 10000.0f;
}

constexpr PresentOutput SelectPresentOutput(bool native_hdr, bool sdr_transport_eligible,
                                            bool desktop_known, bool desktop_hdr,
                                            float sdr_white) {
  if (native_hdr) {
    return PresentOutput::kNativeHdr;
  }
  if (!sdr_transport_eligible || !desktop_known) {
    return PresentOutput::kSdr;
  }
  if (!desktop_hdr) {
    return PresentOutput::kSdrRgb10;
  }
  if (ValidDesktopSdrWhite(sdr_white)) {
    return PresentOutput::kSdrPaperWhite;
  }
  return PresentOutput::kSdr;
}

constexpr const char* PresentOutputName(PresentOutput output) {
  switch (output) {
    case PresentOutput::kNativeHdr: return "HDR10";
    case PresentOutput::kSdrPaperWhite: return "SDR via HDR10";
    case PresentOutput::kSdrRgb10: return "SDR via RGB10A2";
    default: return "SDR";
  }
}

}  // namespace mcla::gpu
