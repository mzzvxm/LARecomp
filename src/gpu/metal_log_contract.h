#pragma once

#include <cstdint>
#include <utility>

namespace mcla::gpu::metal_log_contract {

inline constexpr uint64_t kPassDetailThresholdNs = 50'000'000;

// Per-frame data belongs in the frame log. Keep the injected console callback
// here so tests guard the same decision as TraceHitch without writing a line.
template <typename Record, typename ConsoleLog>
void RecordFrame(bool enabled, Record&& record, ConsoleLog&& console_log) {
  if (!enabled) return;
  std::forward<Record>(record)();
  (void)console_log;
}

// A renderer emits one cumulative total when its frame log was active.
template <typename Log>
bool LogSessionTotal(bool enabled, bool& written, Log&& log) {
  if (!enabled || written) return false;
  std::forward<Log>(log)();
  written = true;
  return true;
}

inline constexpr bool ShouldDetail(uint64_t gpu_ns) {
  return gpu_ns > kPassDetailThresholdNs;
}

template <typename Log>
bool LogPassDetail(uint64_t gpu_ns, Log&& log) {
  if (!ShouldDetail(gpu_ns)) return false;
  std::forward<Log>(log)();
  return true;
}

}  // namespace mcla::gpu::metal_log_contract
