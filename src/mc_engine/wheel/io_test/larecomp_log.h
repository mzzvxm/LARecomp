#pragma once
// Stands in for src/larecomp_log.h in wheel_io_test: each line's format text, without its arguments.
#include <cstdio>
namespace wheel_io_test {
template <class... Args>
inline void Log(const char* format, Args&&...) {
    std::printf("  log: %s\n", format);
}
}  // namespace wheel_io_test
#define LARECOMP_APP_INFO(...) ::wheel_io_test::Log(__VA_ARGS__)
#define LARECOMP_APP_WARN(...) ::wheel_io_test::Log(__VA_ARGS__)
