#pragma once

#include "os/executable_path_macos.h"
#include <filesystem>

namespace larecomp::os {

inline std::filesystem::path MacExecutableDirectory(const std::filesystem::path& executable,
                                                    const std::filesystem::path& fallback) {
  return executable.empty() ? fallback : executable.parent_path();
}

}  // namespace larecomp::os
