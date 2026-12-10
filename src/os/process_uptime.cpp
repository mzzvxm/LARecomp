#include "process_uptime.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace larecomp::os {

std::optional<double> ProcessUptimeMilliseconds() {
#ifdef _WIN32
  FILETIME created{}, exited{}, kernel{}, user{}, now{};
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return std::nullopt;
  GetSystemTimeAsFileTime(&now);
  ULARGE_INTEGER start{}, end{};
  start.LowPart = created.dwLowDateTime; start.HighPart = created.dwHighDateTime;
  end.LowPart = now.dwLowDateTime; end.HighPart = now.dwHighDateTime;
  return ElapsedMilliseconds(start.QuadPart, end.QuadPart);
#else
  return std::nullopt;
#endif
}

}  // namespace larecomp::os
