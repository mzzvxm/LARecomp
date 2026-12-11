#pragma once

#if defined(__APPLE__)
#include <mach-o/dyld.h>

#include <cstdlib>
#include <string>
#include <vector>

namespace larecomp::marker {

// Resolve links so the launcher and the running executable identify the same file.
inline std::string ResolveProgramPath(const char* path) {
    char* resolved = realpath(path, nullptr);
    if (!resolved) return {};
    std::string result(resolved);
    std::free(resolved);
    return result;
}

inline std::string MacProgramPath() {
    uint32_t size = 0;
    if (_NSGetExecutablePath(nullptr, &size) != -1 || !size) return {};
    std::vector<char> path(size);
    if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
    return ResolveProgramPath(path.data());
}

}  // namespace larecomp::marker
#endif
