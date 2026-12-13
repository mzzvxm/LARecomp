#pragma once

#include <cstdint>

namespace mcla::gpu {

// A valid shadow with an empty dirty mask cannot produce deltas unless the
// diagnostic asks to check every block.
template <typename Collect>
inline void GatherConstantBank(bool valid, bool verify, uint64_t dirty, uint32_t& count,
                               Collect collect) {
  if (valid && !verify && dirty == 0) {
    count = 0;
    return;
  }
  collect();
}

}  // namespace mcla::gpu
