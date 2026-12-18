#pragma once

#include <cstdlib>
#include <string>
#include <string_view>

namespace larecomp {

inline std::string TakeRunId() {
  const char* value = std::getenv("LARECOMP_RUN_ID");
  std::string id = value ? value : "";
#if defined(_WIN32)
  _putenv_s("LARECOMP_RUN_ID", "");
#elif defined(__unix__) || defined(__APPLE__)
  unsetenv("LARECOMP_RUN_ID");
#endif
  if (id.size() < 8 || id.size() > 32) return {};
  for (char c : id) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return {};
  }
  return id;
}

inline std::string SessionLine(std::string_view build, std::string_view id) {
  std::string line = "LA Recompiled - LARecomp Team | ";
  line += build;
  if (!id.empty()) { line += " | run "; line += id; }
  return line;
}

}  // namespace larecomp
