#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <dispatch/dispatch.h>

namespace mcla::gpu::metal_fg {

// A successful wait consumes one signal, like Plume's ordinary Metal fence wait.
inline bool WaitFence(dispatch_semaphore_t semaphore, uint64_t timeout_ns) {
  if (!semaphore) return false;
  const auto bounded = static_cast<int64_t>(std::min<uint64_t>(
      timeout_ns, std::numeric_limits<int64_t>::max()));
  return dispatch_semaphore_wait(semaphore, dispatch_time(DISPATCH_TIME_NOW, bounded)) == 0;
}

}  // namespace mcla::gpu::metal_fg
