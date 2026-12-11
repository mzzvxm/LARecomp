#pragma once
#include <cstdint>
#include <optional>
#if defined(__APPLE__)
#include "restart_handoff_linux.h"
#include <libproc.h>
#include <unistd.h>
#include <cerrno>
#include <csignal>
#endif

namespace mcla::restart {
// PID alone is not an identity: the OS may reuse it between the spawn and wait.
struct MacProcessIdentity {
  int pid;
  std::uint64_t started;
};

inline std::optional<MacProcessIdentity> MacIdentity(int pid, std::uint64_t seconds,
                                                     std::uint64_t microseconds) {
  if (pid <= 0 || seconds == 0 || microseconds >= 1000000 ||
      seconds > (UINT64_MAX - microseconds) / 1000000) return std::nullopt;
  return MacProcessIdentity{pid, seconds * 1000000 + microseconds};
}

#if defined(__APPLE__)
inline std::optional<MacProcessIdentity> MacIdentityOf(int pid) {
  proc_bsdinfo info{};
  if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != sizeof(info) ||
      info.pbi_pid != static_cast<uint32_t>(pid)) return std::nullopt;
  return MacIdentity(pid, info.pbi_start_tvsec, info.pbi_start_tvusec);
}

inline linux_handoff::ProcessResult MacUninspectable(int signal_error) {
  namespace h = linux_handoff;
  // A process can be uninspectable during exit while its PID still exists. Wait,
  // but never start until absence is confirmed; the handoff has a timeout.
  if (signal_error == 0) return {h::ProcessState::Running};
  if (signal_error == ESRCH) return {h::ProcessState::Exited};
  return {h::ProcessState::CheckFailed, signal_error};
}

inline linux_handoff::ProcessResult MacProbe(linux_handoff::ProcessIdentity expected) {
  namespace h = linux_handoff;
  if (expected.pid == getpid()) return {h::ProcessState::IdentityMismatch};
  if (const auto actual = MacIdentityOf(expected.pid)) {
    return {actual->started == expected.start_ticks ? h::ProcessState::Running
                                                    : h::ProcessState::IdentityMismatch};
  }
  return MacUninspectable(kill(expected.pid, 0) == 0 ? 0 : errno);
}
#endif
}  // namespace mcla::restart
