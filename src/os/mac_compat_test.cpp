// Standalone: clang++ -std=c++23 -mmacosx-version-min=13.3 -Isrc
// src/os/mac_compat_test.cpp src/gpu/cycles.cpp -o mac_compat_test && ./mac_compat_test
#include "gpu/cycles.h"
#include "mc_engine/core/restart_macos.h"
#include "os/from_chars_double_macos.h"
#include "os/process_vm_readv_macos.h"

#include <chrono>
#include <cstring>
#include <string_view>
#include <sys/mman.h>
#include <thread>

int main() {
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
  auto parse = [](std::string_view s, double expected, std::errc error, size_t consumed) {
    double value = 7;
    auto result = MacFromCharsDouble(s.data(), s.data() + s.size(), value);
    return result.ec == error && result.ptr == s.data() + consumed &&
           (error != std::errc{} ? value == 7 : value == expected);
  };
  if (!parse("-1.25e2", -125, {}, 7) || !parse("1.5tail", 1.5, {}, 3) ||
      !parse("+1", 0, std::errc::invalid_argument, 0) ||
      !parse(" 1", 0, std::errc::invalid_argument, 0) ||
      !parse("0x12", 0, {}, 1) ||
      !parse("1e9999", 0, std::errc::result_out_of_range, 6) ||
      !parse("1e-9999", 0, std::errc::result_out_of_range, 7)) return 1;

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
  return munmap(region, page * 2) != 0;
}
