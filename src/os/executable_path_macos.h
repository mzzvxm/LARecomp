#pragma once

#include <mach-o/dyld.h>

#include <cstdlib>
#include <string>
#include <vector>

namespace larecomp::os {

inline std::string ResolveExecutablePath(const char* path) {
  char* resolved = realpath(path, nullptr);
  if (!resolved) return {};
  std::string result(resolved);
  std::free(resolved);
  return result;
}

inline std::string ResolveExecutablePathOrOriginal(const char* path) {
  const std::string resolved = ResolveExecutablePath(path);
  return resolved.empty() ? std::string(path) : resolved;
}

inline std::string MacExecutablePath() {
  uint32_t size = 0;
  if (_NSGetExecutablePath(nullptr, &size) != -1 || !size) return {};
  std::vector<char> path(size);
  if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
  return ResolveExecutablePathOrOriginal(path.data());
}

}  // namespace larecomp::os
