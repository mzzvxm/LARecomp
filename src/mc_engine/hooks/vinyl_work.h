#pragma once

#include <mutex>

namespace larecomp::vinyl {

// The game has one vinyl work area. It borrows the vehicle's paint and
// layer data until a teardown request marks the work area for reset.
// Keep the request from returning to the vehicle destructor while either
// frame driver can still be using a layer from the previous request.
inline std::recursive_mutex work_area_mutex;

}  // namespace larecomp::vinyl
