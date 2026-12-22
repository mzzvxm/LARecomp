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
// copies the swap chain image (already BGRA8) only when the surface allows
// copy-source images; without that capability it refuses the overlay capture.
// An SDR picture carried through an RGB10A2 or PQ back buffer copies the 8-bit
// composed intermediate before the transport draw; native HDR has no 8-bit SDR
// legacy frame.
template <typename Format>
struct OverlaySourcePlan {
  bool reject_legacy;
  bool reject_no_transfer_source;
  OverlaySourceKind source;
  Format format;
  bool bgra;
};

template <typename Format>
constexpr OverlaySourcePlan<Format> MakeOverlaySourcePlan(
    bool hdr, bool sdr_transport, bool legacy, bool swapchain_transfer, Format sdr_format,
    Format swapchain_format, Format bgra_format) {
  if (hdr && legacy) return {true, false, OverlaySourceKind::kNone, sdr_format, false};
  if (hdr || !legacy) return {false, false, OverlaySourceKind::kNone, sdr_format, false};
  if (sdr_transport) {
    return {false, false, OverlaySourceKind::kSdrTransportImage, sdr_format,
            sdr_format == bgra_format};
  }
  if (!swapchain_transfer) {
    return {false, true, OverlaySourceKind::kNone, swapchain_format, false};
  }
  return {false, false, OverlaySourceKind::kSwapChain, swapchain_format,
          swapchain_format == bgra_format};
}

}  // namespace mcla::gpu::capture_final
