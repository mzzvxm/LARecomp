#pragma once
#include <cstddef>
#include <cstdint>
namespace mcla::gpu {
template <typename Resolve>
inline const uint8_t* DrawBankAddress(size_t count, bool check, Resolve resolve) {
  return count != 0 || check ? resolve() : nullptr;
}
}  // namespace mcla::gpu
