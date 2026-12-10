#include "process_uptime.h"
#include <cstdio>

int main() {
  int failures = 0;
  auto check = [&](bool ok, const char* name) { if (!ok) { ++failures; std::printf("FAIL %s\n", name); } };
  const auto elapsed = larecomp::os::ElapsedMilliseconds(100000, 125000);
  check(elapsed && *elapsed == 2.5, "100 ns ticks to milliseconds");
  check(!larecomp::os::ElapsedMilliseconds(2, 1), "backwards clock is unavailable");
#ifdef _WIN32
  const auto process = larecomp::os::ProcessUptimeMilliseconds();
  check(process && *process >= 0, "current process uptime");
#else
  check(!larecomp::os::ProcessUptimeMilliseconds(), "unsupported platform returns no time");
#endif
  std::printf("process uptime: %d failure(s)\n", failures);
  return failures != 0;
}
