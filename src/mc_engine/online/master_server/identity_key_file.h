#pragma once

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>

namespace larecomp::identity {

inline const char* KeyFileProblem(const struct stat& info) {
    if (S_ISLNK(info.st_mode)) return "symbolic link";
    if (!S_ISREG(info.st_mode)) return "not a regular file";
    if (info.st_uid != geteuid()) return "owned by another user";
    return nullptr;
}

}  // namespace larecomp::identity
#endif
