#pragma once

#include <cstdint>
#include <limits>
#include <optional>

namespace mcla::gpu::metal_timestamp {

struct Sample {
  uint64_t cpu = 0;
  uint64_t gpu = 0;
};

// Metal's simultaneous CPU samples are nanoseconds; its GPU counter can use a
// different clock. The samples must bracket the timestamps being measured.
inline std::optional<uint64_t> Duration(Sample before, Sample after, uint64_t first, uint64_t last) {
  if (!before.cpu || !before.gpu || after.cpu <= before.cpu || after.gpu <= before.gpu ||
      first < before.gpu || last < first || last > after.gpu ||
      last == std::numeric_limits<uint64_t>::max()) return std::nullopt;
  const long double ns = static_cast<long double>(last - first) *
      static_cast<long double>(after.cpu - before.cpu) / static_cast<long double>(after.gpu - before.gpu);
  if (ns > static_cast<long double>(std::numeric_limits<uint64_t>::max())) return std::nullopt;
  return static_cast<uint64_t>(ns);
}

}  // namespace mcla::gpu::metal_timestamp
