#pragma once

#if defined(__APPLE__)
#include "os/executable_path_macos.h"
#include <string>

namespace larecomp::marker {

// Resolve links so the launcher and the running executable identify the same file.
inline std::string ResolveProgramPath(const char* path) {
    return larecomp::os::ResolveExecutablePath(path);
}

inline std::string MacProgramPath() {
    return larecomp::os::MacExecutablePath();
}

}  // namespace larecomp::marker
#endif
