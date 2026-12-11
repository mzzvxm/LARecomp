#pragma once
#include <cstdint>
#include <optional>
#if defined(__APPLE__)
#include "restart_handoff_linux.h"
#include <libproc.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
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
inline const char* MacHandoffFailure(linux_handoff::HandoffStatus status) {
  using S = linux_handoff::HandoffStatus;
  switch (status) {
    case S::MalformedToken: return "The restart command has an invalid handoff token.";
    case S::DuplicateToken: return "The restart command has more than one handoff token.";
    case S::IdentityMismatch: return "The previous game's process identity did not match the restart token.";
    case S::TimedOut: return "The game that was restarting is still running.";
    case S::CheckFailed: return "Could not verify the previous game's process.";
    case S::NoHandoff:
    case S::Exited: return "";
  }
  return "The restart handoff failed.";
}

inline std::optional<proc_bsdinfo> MacProcessInfo(int pid) {
  proc_bsdinfo info{};
  if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != sizeof(info) ||
      info.pbi_pid != static_cast<uint32_t>(pid)) return std::nullopt;
  return info;
}

inline std::optional<MacProcessIdentity> MacIdentityOf(int pid) {
  const auto info = MacProcessInfo(pid);
  return info ? MacIdentity(pid, info->pbi_start_tvsec, info->pbi_start_tvusec) : std::nullopt;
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
  // A readable process record does not imply permission to signal that process.
  if (kill(expected.pid, 0) != 0) return MacUninspectable(errno);
  if (const auto info = MacProcessInfo(expected.pid)) {
    if (const auto actual = MacIdentity(expected.pid, info->pbi_start_tvsec, info->pbi_start_tvusec)) {
      if (actual->started != expected.start_ticks) return {h::ProcessState::IdentityMismatch};
      return {info->pbi_status == SZOMB ? h::ProcessState::Exited : h::ProcessState::Running};
    }
  }
  const int signal_error = kill(expected.pid, 0) == 0 ? 0 : errno;
  if (signal_error != 0) return MacUninspectable(signal_error);
  // proc_pidinfo can stop exposing an unreaped child before its PID disappears.
  // KERN_PROC_PID still provides its start time and status without collecting it.
  int mib[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, expected.pid};
  kinfo_proc info{};
  size_t length = sizeof(info);
  if (sysctl(mib, 4, &info, &length, nullptr, 0) == 0 && length == sizeof(info) &&
      info.kp_proc.p_pid == expected.pid) {
    const auto actual = MacIdentity(expected.pid, info.kp_proc.p_starttime.tv_sec,
                                    info.kp_proc.p_starttime.tv_usec);
    if (actual) {
      if (actual->started != expected.start_ticks) return {h::ProcessState::IdentityMismatch};
      if (info.kp_proc.p_stat == SZOMB) return {h::ProcessState::Exited};
    }
  }
  return MacUninspectable(0);
}
#endif
}  // namespace mcla::restart
