#pragma once
// Stands in for src/larecomp_log.h in wheel_io_test: each line's format text, without its arguments.
#include <cstdio>
#include <string>
#include <vector>
namespace wheel_io_test {
inline std::vector<std::string>& Said() {  // for a test that reads the log; one thread only
    static std::vector<std::string> said;
    return said;
}
template <class... Args>
inline void Log(const char* format, Args&&...) {
    std::printf("  log: %s\n", format);
#ifdef WHEEL_TEST_KEEPS_LOG
    Said().emplace_back(format);
#endif
}
}  // namespace wheel_io_test
#define LARECOMP_APP_INFO(...) ::wheel_io_test::Log(__VA_ARGS__)
#define LARECOMP_APP_WARN(...) ::wheel_io_test::Log(__VA_ARGS__)
#define LARECOMP_APP_ERROR(...) ::wheel_io_test::Log(__VA_ARGS__)
