// Making guest pages writable where the guest heap's own Protect does not do it, and asking whether they are (mc_engine/hooks/
// dev_options.cpp, macOS and Linux; Windows has VirtualProtect and VirtualQuery there).
#pragma once

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif
#include <sys/mman.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#if !defined(__APPLE__)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#endif

namespace larecomp::os {

// Is every byte of the range mapped and writable?
#if defined(__APPLE__)
inline bool ScratchRangeWritable(const void* start, size_t length) {
  const auto first = reinterpret_cast<uintptr_t>(start);
  if (!length || first > std::numeric_limits<uintptr_t>::max() - length) return false;
  const uintptr_t end = first + length;
  mach_vm_address_t address = first;
  while (address < end) {
    const mach_vm_address_t wanted = address;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info{};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    const auto result = mach_vm_region(mach_task_self(), &address, &size, VM_REGION_BASIC_INFO_64,
        reinterpret_cast<vm_region_info_t>(&info), &count, &object);
    if (object != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), object);
    if (result != KERN_SUCCESS || address > wanted || !(info.protection & VM_PROT_WRITE) ||
        !size || address > std::numeric_limits<uintptr_t>::max() - size) return false;
    address += size;
  }
  return true;
}
#else
inline bool ScratchRangeWritable(const void* start, size_t length) {
  const auto first = reinterpret_cast<uintptr_t>(start);
  if (!length || first > std::numeric_limits<uintptr_t>::max() - length) return false;
  const uintptr_t end = first + length;
  // One mapping a line, "from-to perms ...", in rising order.
  std::FILE* maps = std::fopen("/proc/self/maps", "re");
  if (!maps) return false;
  uintptr_t covered = first;
  char line[512];
  bool fresh = true;  // a long path spills over into further reads, which are not mappings
  while (covered < end && std::fgets(line, sizeof(line), maps)) {
    const bool starts = fresh;
    fresh = std::strchr(line, '\n') != nullptr;
    if (!starts) continue;
    char* at = nullptr;
    const auto from = static_cast<uintptr_t>(std::strtoull(line, &at, 16));
    if (*at != '-') continue;
    const auto to = static_cast<uintptr_t>(std::strtoull(at + 1, &at, 16));
    if (to <= covered) continue;
    if (from > covered || at[0] != ' ' || at[2] != 'w') break;  // a hole, or a mapping that may not be written
    covered = to;
  }
  std::fclose(maps);
  return covered >= end;
}
#endif

inline bool MakeScratchWritable(void* start, size_t length) {
  const long page = sysconf(_SC_PAGESIZE);
  const auto first = reinterpret_cast<uintptr_t>(start);
  if (page <= 0 || !length || first > std::numeric_limits<uintptr_t>::max() - length) return false;
  const auto page_size = static_cast<uintptr_t>(page);
  const uintptr_t end = first + length;
  if (end > std::numeric_limits<uintptr_t>::max() - (page_size - 1)) return false;
  const uintptr_t aligned_start = first - first % page_size;
  const uintptr_t aligned_end = ((end + page_size - 1) / page_size) * page_size;
  return mprotect(reinterpret_cast<void*>(aligned_start), aligned_end - aligned_start,
                  PROT_READ | PROT_WRITE) == 0 && ScratchRangeWritable(start, length);
}

}  // namespace larecomp::os
