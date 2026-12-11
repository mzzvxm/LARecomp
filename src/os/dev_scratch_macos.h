#pragma once

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <limits>

namespace larecomp::os {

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
