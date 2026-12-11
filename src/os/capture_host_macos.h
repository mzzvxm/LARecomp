#pragma once

#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace larecomp::os {

// Speculative file-backed pages occur in both counts. The counters are sampled
// separately, so clamp if speculative happened to grow beyond free.
constexpr uint64_t CaptureAvailablePages(uint32_t free, uint32_t speculative, uint32_t purgeable, uint32_t external) {
  return uint64_t(free > speculative ? free - speculative : 0) + purgeable + external;
}

inline uint64_t CaptureAvailablePhysicalBytes() {
  const long page_size = sysconf(_SC_PAGESIZE);
  if (page_size <= 0) return 0;
  vm_statistics64_data_t stats{};
  mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
  const mach_port_t host = mach_host_self();
  const kern_return_t result = host_statistics64(host, HOST_VM_INFO64,
      reinterpret_cast<host_info64_t>(&stats), &count);
  mach_port_deallocate(mach_task_self(), host);
  if (result != KERN_SUCCESS) return 0;
  if (count < HOST_VM_INFO64_REV1_COUNT) return 0;
  return CaptureAvailablePages(stats.free_count, stats.speculative_count, stats.purgeable_count, stats.external_page_count) * uint64_t(page_size);
}

inline std::filesystem::path CaptureExecutablePath() {
  uint32_t size = 0;
  if (_NSGetExecutablePath(nullptr, &size) != -1 || !size) return {};
  std::vector<char> path(size);
  if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
  std::error_code error;
  const auto resolved = std::filesystem::canonical(path.data(), error);
  return error ? std::filesystem::path(path.data()) : resolved;
}

}  // namespace larecomp::os
