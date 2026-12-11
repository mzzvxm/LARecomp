#pragma once

namespace larecomp::os {
constexpr const char* PlatformName() {
#if defined(_WIN32)
  return "windows";
#elif defined(__APPLE__)
  return "macos";
#else
  return "linux";
#endif
}
}  // namespace larecomp::os
