// Standalone: clang++ -std=c++23 -mmacosx-version-min=26.0 -Isrc
// src/os/mac_compat_test.cpp src/gpu/cycles.cpp -o mac_compat_test && ./mac_compat_test
#include "gpu/cycles.h"
#include "mc_engine/core/restart_macos.h"
#include "os/process_vm_readv_macos.h"
#include "os/capture_host_macos.h"
#include "os/dev_scratch_macos.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <thread>

int main() {
  using larecomp::os::CaptureAvailablePages;
  static_assert(CaptureAvailablePages(100, 10, 20, 30) == 140);
  static_assert(CaptureAvailablePages(5, 9, 20, 30) == 50);
  static_assert(CaptureAvailablePages(0, 0, 0, 0) == 0);
  static_assert(CaptureAvailablePages(UINT32_MAX, 0, UINT32_MAX, UINT32_MAX) == uint64_t(UINT32_MAX) * 3);
  const uint64_t available = larecomp::os::CaptureAvailablePhysicalBytes();
  std::printf("capture_available_bytes=%llu\n", static_cast<unsigned long long>(available));
  if (!available) return 10;
  const auto executable = larecomp::os::CaptureExecutablePath();
  if (executable.empty() || !executable.is_absolute() || !std::filesystem::is_regular_file(executable)) return 11;
  const char* normal[] = {"game", "--probe_machine=output"};
  const char* handoff[] = {"game", "--larecomp_restart_wait_pid=1:2"};
  const char* bare[] = {"game", "--larecomp_restart_wait_pid"};
  if (!mcla::restart::MacNormalStart(2, normal) ||
      mcla::restart::MacNormalStart(2, handoff) ||
      mcla::restart::MacNormalStart(2, bare) ||
      mcla::restart::MacNormalStart(0, nullptr)) return 9;
  const uint64_t before = mcla::gpu::cycles::Now();
  mcla::gpu::cycles::Measure();
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  mcla::gpu::cycles::Measure();
  if (mcla::gpu::cycles::Now() <= before || mcla::gpu::cycles::NsPerCycle() <= 0) return 8;
  const size_t page = static_cast<size_t>(getpagesize());
  auto* region = static_cast<char*>(mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE,
                                          MAP_PRIVATE | MAP_ANON, -1, 0));
  if (region == MAP_FAILED) return 2;
  std::memcpy(region + page - 4, "abcd", 4);
  if (mprotect(region + page, page, PROT_NONE)) return 3;
  char dst[8]{};
  iovec local{dst, 4}, source{region + page - 4, 4};
  if (process_vm_readv(getpid(), &local, 1, &source, 1, 0) != 4 ||
      std::memcmp(dst, "abcd", 4)) return 4;
  source = {region + page, 1};
  if (process_vm_readv(getpid(), &local, 1, &source, 1, 0) != -1 || errno != EFAULT) return 5;
  source = {region + page - 4, 8};
  local = {dst, 8};
  if (process_vm_readv(getpid(), &local, 1, &source, 1, 0) == 8) return 6;
  if (process_vm_readv(getpid(), &local, 0, &source, 1, 0) != -1 || errno != EINVAL) return 7;
  if (larecomp::os::ScratchRangeWritable(region + page - 4, 8)) return 12;
  if (!larecomp::os::MakeScratchWritable(region + page - 4, 8)) return 13;
  if (!larecomp::os::ScratchRangeWritable(region + page - 4, 8)) return 14;
  region[page] = 'z';
  if (region[page] != 'z') return 15;
  if (larecomp::os::MakeScratchWritable(region, 0)) return 16;
  return munmap(region, page * 2) != 0;
}
