#pragma once

#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace larecomp::os {

// Count only immediately free and purgeable pages. Inactive pages may still
// contain dirty data, so treating all of them as available overstates headroom.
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
  return (uint64_t(stats.free_count) + uint64_t(stats.purgeable_count)) * uint64_t(page_size);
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
