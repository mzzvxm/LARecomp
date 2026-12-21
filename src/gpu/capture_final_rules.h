#pragma once

namespace mcla::gpu::capture_final {

// The final image is drawn by the SDR present pipeline, independently of the
// swap chain format used when capture started.
template <typename Format>
struct Plan {
  bool reject_legacy;
  bool final;
  Format format;
  bool bgra;
};

template <typename Format>
constexpr Plan<Format> MakePlan(bool hdr, bool legacy, bool requested, Format sdr_format,
                                Format bgra_format) {
  return {hdr && legacy, !hdr && (legacy || requested), sdr_format,
          !hdr && sdr_format == bgra_format};
}

enum class OverlaySourceKind : uint8_t { kNone, kSwapChain, kSdrTransportImage };

// The final overlay readback always keeps the 8-bit SDR contract. Plain SDR
// copies the swap chain image (already BGRA8); an SDR picture carried through
// an RGB10A2 or PQ back buffer copies the 8-bit composed intermediate before
// the transport draw; native HDR has no 8-bit SDR legacy frame.
template <typename Format>
struct OverlaySourcePlan {
  bool reject_legacy;
  OverlaySourceKind source;
  Format format;
  bool bgra;
};

template <typename Format>
constexpr OverlaySourcePlan<Format> MakeOverlaySourcePlan(
    bool hdr, bool sdr_transport, bool legacy, Format sdr_format, Format swapchain_format,
    Format bgra_format) {
  if (hdr && legacy) return {true, OverlaySourceKind::kNone, sdr_format, false};
  if (hdr || !legacy) return {false, OverlaySourceKind::kNone, sdr_format, false};
  const Format source_format = sdr_transport ? sdr_format : swapchain_format;
  return {false, sdr_transport ? OverlaySourceKind::kSdrTransportImage : OverlaySourceKind::kSwapChain,
          source_format, source_format == bgra_format};
}

}  // namespace mcla::gpu::capture_final
