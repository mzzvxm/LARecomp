#pragma once

#include <cstdint>
#include <vector>

namespace mcla::gpu::hdr {

inline constexpr int kDisplayConfigQueryAttempts = 2;

// The display list can change between sizing and querying it. Start with fresh counts and
// buffers after an insufficient-buffer result, since the failed query can change the counts.
template <typename Path, typename Mode, typename ReadSizes, typename Query, typename Status>
std::vector<Path> QueryActiveDisplayPaths(ReadSizes read_sizes, Query query, Status success,
                                          Status insufficient_buffer) {
  for (int attempt = 0; attempt < kDisplayConfigQueryAttempts; ++attempt) {
    std::uint32_t path_count = 0;
    std::uint32_t mode_count = 0;
    if (read_sizes(path_count, mode_count) != success) {
      return {};
    }
    std::vector<Path> paths(path_count);
    std::vector<Mode> modes(mode_count);
    const auto status = query(path_count, paths.data(), mode_count, modes.data());
    if (status == success) {
      paths.resize(path_count);
      return paths;
    }
    if (status != insufficient_buffer) {
      return {};
    }
  }
  return {};
}

}  // namespace mcla::gpu::hdr
