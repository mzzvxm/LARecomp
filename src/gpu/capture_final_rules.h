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

}  // namespace mcla::gpu::capture_final
