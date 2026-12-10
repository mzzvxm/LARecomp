#pragma once

#include <cstdint>
#include <optional>

namespace larecomp::os {

constexpr std::optional<double> ElapsedMilliseconds(uint64_t start, uint64_t end) {
  if (end < start) return std::nullopt;
  return double(end - start) / 10000.0;
}

// Empty where process start time is unavailable.
std::optional<double> ProcessUptimeMilliseconds();

}  // namespace larecomp::os
