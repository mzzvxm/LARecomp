// Standalone: clang++ -std=c++23 -mmacosx-version-min=26.0 -Isrc
// src/os/mac_compat_test.cpp src/gpu/cycles.cpp -o mac_compat_test && ./mac_compat_test
#include "gpu/cycles.h"
#include "mc_engine/core/restart_macos.h"
#include "os/process_vm_readv_macos.h"
#include "os/capture_host_macos.h"
#include "os/dev_scratch_macos.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <utility>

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
  const char* tmpdir = std::getenv("TMPDIR");
  if (!tmpdir) return 20;
  const auto missing = std::string(tmpdir) + "/larecomp-nonexistent-executable";
  if (larecomp::os::ResolveExecutablePathOrOriginal(missing.c_str()) != missing ||
      larecomp::os::ResolveExecutablePathOrOriginal(executable.c_str()) != executable.string()) return 20;
  const auto identity = mcla::restart::MacIdentity(123, 45, 678);
  if (!identity || identity->pid != 123 || identity->started != 45000678 ||
      mcla::restart::MacIdentity(0, 45, 0) || mcla::restart::MacIdentity(123, 0, 0) ||
      mcla::restart::MacIdentity(123, 45, 1000000) ||
      mcla::restart::MacIdentity(123, UINT64_MAX, 0)) return 9;
  int sync[2];
  if (pipe(sync) != 0) return 12;
  const pid_t child = fork();
  if (child == 0) {
    close(sync[1]);
    char byte;
    (void)read(sync[0], &byte, 1);
    _exit(0);
  }
  close(sync[0]);
  if (child < 0) { close(sync[1]); return 13; }
  const auto child_id = mcla::restart::MacIdentityOf(child);
  namespace handoff = mcla::restart::linux_handoff;
  const auto self_id = mcla::restart::MacIdentityOf(getpid());
  if (!self_id || mcla::restart::MacProbe({getpid(), self_id->started}).state !=
                      handoff::ProcessState::IdentityMismatch) return 19;
  for (const auto& [failure, expected] : {
           std::pair{handoff::HandoffStatus::MalformedToken, "invalid"},
           std::pair{handoff::HandoffStatus::DuplicateToken, "more than one"},
           std::pair{handoff::HandoffStatus::IdentityMismatch, "identity"},
           std::pair{handoff::HandoffStatus::TimedOut, "still running"},
           std::pair{handoff::HandoffStatus::CheckFailed, "verify"}}) {
    if (std::string_view(mcla::restart::MacHandoffFailure(failure)).find(expected) == std::string_view::npos) return 18;
  }
  if (mcla::restart::MacUninspectable(0).state != handoff::ProcessState::Running ||
      mcla::restart::MacUninspectable(ESRCH).state != handoff::ProcessState::Exited ||
      mcla::restart::MacUninspectable(EPERM).state != handoff::ProcessState::CheckFailed) return 17;
  bool probe_ok = child_id &&
      mcla::restart::MacProbe({child, child_id->started}).state == handoff::ProcessState::Running &&
      mcla::restart::MacProbe({child, child_id->started + 1}).state == handoff::ProcessState::IdentityMismatch;
  close(sync[1]);
  // Observe the exit without collecting the child: the restart probe must not
  // wait for the old process's parent to reap it.
  siginfo_t exited{};
  const bool zombie = waitid(P_PID, child, &exited, WEXITED | WNOWAIT) == 0 && exited.si_pid == child;
  const bool zombie_exited = zombie && child_id &&
      mcla::restart::MacProbe({child, child_id->started}).state == handoff::ProcessState::Exited;
  const bool zombie_mismatch = zombie && child_id &&
      mcla::restart::MacProbe({child, child_id->started + 1}).state == handoff::ProcessState::IdentityMismatch;
  std::printf("%s uncollected child is exited; identity still checked\n",
              zombie_exited && zombie_mismatch ? "PASS" : "FAIL");
  int status = 0;
  probe_ok = waitpid(child, &status, 0) == child && WIFEXITED(status) && probe_ok && zombie_exited && zombie_mismatch;
  if (child_id) probe_ok = probe_ok &&
      mcla::restart::MacProbe({child, child_id->started}).state == handoff::ProcessState::Exited;
  if (!probe_ok) return 14;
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
