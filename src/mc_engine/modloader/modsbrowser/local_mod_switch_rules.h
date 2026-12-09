#pragma once

#include <filesystem>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace mc::modloader {

enum class LocalModMoveState { kMoved, kOccupied, kInaccessible, kUnsupported, kFailed };

struct LocalModMoveResult {
    LocalModMoveState state;
    std::error_code error;
};

// The filesystem checks for an occupied destination as part of the move.
inline std::error_code RenameLocalModNoReplace(const std::filesystem::path& from, const std::filesystem::path& to) {
#if defined(_WIN32)
    if (MoveFileExW(from.c_str(), to.c_str(), 0)) return {};
    return {static_cast<int>(GetLastError()), std::system_category()};
#elif defined(__linux__) && defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
    if (syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0) return {};
    return {errno, std::generic_category()};
#else
    return std::make_error_code(std::errc::function_not_supported);
#endif
}

inline LocalModMoveState ClassifyLocalModMove(const std::error_code& error) {
    using enum LocalModMoveState;
    if (!error) return kMoved;
#if defined(_WIN32)
    if (error.category() == std::system_category()) {
        switch (error.value()) {
        case ERROR_ALREADY_EXISTS:
        case ERROR_FILE_EXISTS:
            return kOccupied;
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:
        case ERROR_WRITE_PROTECT:
            return kInaccessible;
        case ERROR_INVALID_FUNCTION:
        case ERROR_CALL_NOT_IMPLEMENTED:
        case ERROR_NOT_SUPPORTED:
        case ERROR_NOT_SAME_DEVICE:
            return kUnsupported;
        }
    }
#endif
    if (error == std::errc::file_exists || error == std::errc::directory_not_empty) return kOccupied;
    if (error == std::errc::permission_denied || error == std::errc::operation_not_permitted ||
        error == std::errc::read_only_file_system) return kInaccessible;
    if (error == std::errc::function_not_supported || error == std::errc::operation_not_supported ||
        error == std::errc::cross_device_link || error == std::errc::invalid_argument) return kUnsupported;
    return kFailed;
}

template <class Rename = decltype(&RenameLocalModNoReplace)>
LocalModMoveResult SwitchLocalMod(const std::filesystem::path& from, const std::filesystem::path& to,
                                  const Rename& rename = RenameLocalModNoReplace) {
    const auto error = rename(from, to);
    return {ClassifyLocalModMove(error), error};
}

}  // namespace mc::modloader
