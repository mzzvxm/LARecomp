// Host check of the capture point's name, selection and names.
#include <cstdio>
#include <cstring>

#include "capture_overlay.h"

namespace overlay = mc::cinematic::capture::overlay;

namespace {
int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL: %s\n", what);
    }
}
}  // namespace

int main() {
    Check(std::strcmp(overlay::kSettingName, "mcla_capture_overlay") == 0,
          "the hidden setting is mcla_capture_overlay");
    Check(!overlay::kDefaultEnabled &&
              overlay::SelectPoint(overlay::kDefaultEnabled) == overlay::Point::kGuest &&
              !overlay::IncludesOverlay(overlay::Point::kGuest) &&
              std::strcmp(overlay::PointName(overlay::Point::kGuest), "guest") == 0,
          "off by default keeps the existing capture point and name");
    Check(overlay::SelectPoint(true) == overlay::Point::kFinalOverlay &&
              overlay::IncludesOverlay(overlay::Point::kFinalOverlay) &&
              std::strcmp(overlay::PointName(overlay::Point::kFinalOverlay), "final-overlay") == 0,
          "on selects the final frame after the overlay and names it");
    Check(std::strcmp(overlay::PointName(overlay::Point::kGuest),
                      overlay::PointName(overlay::Point::kFinalOverlay)) != 0,
          "the two capture point names differ");
    Check(overlay::Eligible(true, true, true, 1280, 720),
          "the final overlay capture is eligible with the setting, a legacy frame, a source and a size");
    Check(!overlay::Eligible(false, true, true, 1280, 720) &&
              !overlay::Eligible(true, false, true, 1280, 720) &&
              !overlay::Eligible(true, true, false, 1280, 720) &&
              !overlay::Eligible(true, true, true, 0, 720) &&
              !overlay::Eligible(true, true, true, 1280, 0),
          "the final overlay capture needs every eligibility condition");
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
