#pragma once

#include "fg_xess_status.h"

#include <algorithm>
#include <cstdint>

namespace mcla::gpu {

// The context belongs to this probe only; no swap chain or XeLL context is installed.
template <typename Context, typename Create, typename Query, typename Destroy, typename Lost>
XessFgAvailability ProbeXessFg(Create create, Query query, Destroy destroy, Lost lost) {
  if (lost()) return {XessFgReason::kDeviceLost};
  Context context{};
  const auto created = create(context);
  if (lost()) return {XessFgReason::kDeviceLost};
  if (created != XessFgReason::kReady || !context) {
    if (context) {
      const auto destroyed = destroy(context);
      if (lost()) return {XessFgReason::kDeviceLost};
      if (destroyed != XessFgReason::kReady) return {destroyed};
    }
    return {created == XessFgReason::kReady ? XessFgReason::kFailed : created};
  }
  uint32_t interpolations = 0;
  const auto queried = query(context, interpolations);
  if (lost()) return {XessFgReason::kDeviceLost};
  const auto destroyed = destroy(context);
  if (lost()) return {XessFgReason::kDeviceLost};
  if (destroyed != XessFgReason::kReady) return {destroyed};
  if (queried != XessFgReason::kReady) return {queried};
  if (!interpolations) return {XessFgReason::kDevice};
  return {XessFgReason::kReady, 0, uint8_t(std::min(interpolations, 3u) + 1u)};
}

}  // namespace mcla::gpu
