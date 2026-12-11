#pragma once

#if defined(__APPLE__)
#include "os/executable_path_macos.h"
#include <cerrno>
#include <filesystem>
#include <string>
#include <vector>

namespace larecomp::marker {

// Resolve links so the launcher and the running executable identify the same file.
inline std::string ResolveProgramPath(const char* path) {
    return larecomp::os::ResolveExecutablePath(path);
}

// The executable can be unlinked during an update. Resolve each surviving link
// and the parent directory, then retain the missing last component as Linux does.
inline std::string ResolveRemovedProgramPath(std::filesystem::path path) {
    namespace fs = std::filesystem;
    for (int links = 0; links < 40; ++links) {
        std::error_code ec;
        const auto parent = fs::canonical(path.parent_path(), ec);
        if (ec) return {};
        path = parent / path.filename();
        const auto status = fs::symlink_status(path, ec);
        if (ec == std::errc::no_such_file_or_directory) return path.string();
        if (ec || !fs::is_symlink(status)) return {};
        const auto target = fs::read_symlink(path, ec);
        if (ec) return {};
        path = target.is_absolute() ? target : parent / target;
    }
    return {};
}

inline std::string MacProgramPath() {
    uint32_t size = 0;
    if (_NSGetExecutablePath(nullptr, &size) != -1 || !size) return {};
    std::vector<char> path(size);
    if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
    const auto resolved = ResolveProgramPath(path.data());
    if (!resolved.empty() || errno != ENOENT) return resolved;
    return ResolveRemovedProgramPath(path.data());
}

}  // namespace larecomp::marker
#endif
