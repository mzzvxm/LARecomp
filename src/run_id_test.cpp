#include "run_id.h"

#include <cstdio>
#include <cstdlib>
#include <string>

static void Set(const char* value) {
#if defined(_WIN32)
  _putenv_s("LARECOMP_RUN_ID", value ? value : "");
#else
  if (value) setenv("LARECOMP_RUN_ID", value, 1);
  else unsetenv("LARECOMP_RUN_ID");
#endif
}

int main() {
  int failed = 0;
  auto check = [&](bool ok, const char* message) { if (!ok) { std::printf("FAIL %s\n", message); ++failed; } };
  for (const char* value : {"abcdef12", "0123456789aBCDEF0123456789abcdef"}) {
    Set(value);
    auto id = larecomp::TakeRunId();
    check(id == value, "valid run id");
    check(std::getenv("LARECOMP_RUN_ID") == nullptr, "valid id removed from environment");
    check(larecomp::SessionLine("build", id) == std::string("LA Recompiled - LARecomp Team | build | run ") + value,
          "session line contains id");
  }
  for (const char* value : {"", "1234567", "0123456789abcdef0123456789abcdef0", "1234567g", " 12345678"}) {
    Set(value);
    check(larecomp::TakeRunId().empty(), "invalid id ignored");
    check(std::getenv("LARECOMP_RUN_ID") == nullptr, "invalid id removed from environment");
  }
  Set(nullptr);
  check(larecomp::TakeRunId().empty(), "missing id");
  check(larecomp::SessionLine("build", "") == "LA Recompiled - LARecomp Team | build", "original session line");
  std::printf("run id: %s\n", failed ? "FAIL" : "PASS");
  return failed ? 1 : 0;
}
