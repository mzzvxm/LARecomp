#pragma once
// Where a take reads its picture: the guest picture before the SDK overlay
// pass (the long-standing capture), or the final frame after the overlay and
// any SDR transport composition. Pure so the selection and names are tested
// without the game.
#include <cstdint>

namespace mc::cinematic::capture::overlay {

inline constexpr const char* kSettingName = "mcla_capture_overlay";
inline constexpr bool kDefaultEnabled = false;

enum class Point : uint8_t { kGuest, kFinalOverlay };

inline constexpr Point SelectPoint(bool overlay_enabled) {
    return overlay_enabled ? Point::kFinalOverlay : Point::kGuest;
}

inline constexpr bool IncludesOverlay(Point point) { return point == Point::kFinalOverlay; }

inline constexpr const char* PointName(Point point) {
    return IncludesOverlay(point) ? "final-overlay" : "guest";
}

// The complete eligibility decision for the final overlay readback: the
// setting selects that point, a legacy SDR frame is present, an overlay source
// exists, and the source has a size.
inline constexpr bool Eligible(bool overlay_enabled, bool legacy, bool source, uint32_t width,
                               uint32_t height) {
    return IncludesOverlay(SelectPoint(overlay_enabled)) && legacy && source && width != 0 && height != 0;
}

}  // namespace mc::cinematic::capture::overlay
