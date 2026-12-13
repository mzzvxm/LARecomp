#pragma once

#include <cstddef>
#include <cstring>

namespace mcla::gpu {

// Empty delta lists are common. Avoid a library call when there is no data.
template <typename Copy>
inline void CopyDrawDeltaIndices(void* dest, const void* src, size_t count, Copy copy) {
  if (count != 0) copy(dest, src, count);
}

inline void CopyDrawDeltaIndices(void* dest, const void* src, size_t count) {
  CopyDrawDeltaIndices(dest, src, count,
                       [](void* d, const void* s, size_t n) { std::memcpy(d, s, n); });
}

}  // namespace mcla::gpu
