#pragma once

#include "records.h"

namespace mcla::gpu {

// Reserve and fill a draw using the same computed layout.
template <typename Use>
inline void WithDrawLayout(uint32_t decl, uint32_t vs, uint32_t ps, uint32_t inline_bytes,
                           Use use) {
  const DrawRecordLayout layout = ComputeDrawLayout(decl, vs, ps, inline_bytes);
  use(layout);
}

}  // namespace mcla::gpu
