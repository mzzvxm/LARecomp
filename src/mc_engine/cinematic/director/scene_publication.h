#pragma once

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

#include "os/file_replace.h"

namespace mc::cinematic::director {

namespace scene_publication {

inline std::string PathUtf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

inline bool WriteExclusive(const std::filesystem::path& path, const std::string& text, std::string* error) {
#if defined(_WIN32)
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD failure = GetLastError();
        if (error) *error = "cannot create " + PathUtf8(path) + ": " + std::system_category().message(static_cast<int>(failure));
        return false;
    }
    bool ok = true;
    size_t offset = 0;
    while (offset < text.size()) {
        const DWORD count = static_cast<DWORD>(std::min<size_t>(text.size() - offset, 0x7fffffffu));
        DWORD written = 0;
        if (!WriteFile(file, text.data() + offset, count, &written, nullptr) || written == 0) { ok = false; break; }
        offset += written;
    }
    if (ok && !FlushFileBuffers(file)) ok = false;
    DWORD failure = ok ? ERROR_SUCCESS : GetLastError();
    if (!CloseHandle(file)) { if (ok) failure = GetLastError(); ok = false; }
    if (!ok && error) *error = "cannot write or flush " + PathUtf8(path) + ": " + std::system_category().message(static_cast<int>(failure));
#else
    const int file = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (file < 0) {
        const int failure = errno;
        if (error) *error = "cannot create " + PathUtf8(path) + ": " + std::generic_category().message(failure);
        return false;
    }
    bool ok = true;
    size_t offset = 0;
    while (offset < text.size()) {
        const size_t count = std::min<size_t>(text.size() - offset, 0x7fffffffu);
        const ssize_t written = write(file, text.data() + offset, count);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { ok = false; break; }
        offset += static_cast<size_t>(written);
    }
    if (ok && fsync(file) != 0) ok = false;
    int failure = ok ? 0 : errno;
    if (close(file) != 0) { if (ok) failure = errno; ok = false; }
    if (!ok && error) *error = "cannot write or flush " + PathUtf8(path) + ": " + std::generic_category().message(failure);
#endif
    if (!ok) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    return ok;
}

enum class NoReplaceResult { kMoved, kUnsupported, kFailed };

// Publish the complete temporary file without ever replacing another backup.
inline NoReplaceResult MoveNoReplace(const std::filesystem::path& from, const std::filesystem::path& to, std::string* error) {
#if defined(_WIN32)
    if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) return NoReplaceResult::kMoved;
    const DWORD e = GetLastError();
    if (e == ERROR_NOT_SUPPORTED || e == ERROR_INVALID_FUNCTION || e == ERROR_CALL_NOT_IMPLEMENTED) return NoReplaceResult::kUnsupported;
    if (error) *error = "cannot create scene backup " + PathUtf8(to) + ": " + std::system_category().message(static_cast<int>(e));
    return NoReplaceResult::kFailed;
#else
#if defined(__linux__) && defined(SYS_renameat2)
    constexpr unsigned kRenameNoReplace = 1;
    if (syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), kRenameNoReplace) == 0) return NoReplaceResult::kMoved;
    const int rename_error = errno;
    if (rename_error != EINVAL && rename_error != ENOSYS && rename_error != EOPNOTSUPP) {
        if (error) *error = "cannot create scene backup " + PathUtf8(to) + ": " + std::generic_category().message(rename_error);
        return NoReplaceResult::kFailed;
    }
#endif
    if (link(from.c_str(), to.c_str()) == 0) {
        std::error_code ec;
        std::filesystem::remove(from, ec);
        return NoReplaceResult::kMoved;
    }
    const int e = errno;
    if (e == EINVAL || e == ENOSYS || e == EOPNOTSUPP || e == EPERM) return NoReplaceResult::kUnsupported;
    if (error) *error = "cannot create scene backup " + PathUtf8(to) + ": " + std::generic_category().message(e);
    return NoReplaceResult::kFailed;
#endif
}

struct BackupHooks {
    std::function<NoReplaceResult(const std::filesystem::path&, const std::filesystem::path&, std::string*)> move;
};

// A published name must survive a power loss as well as its flushed contents.
inline bool SyncParent(const std::filesystem::path& path, std::string* error) {
#if defined(_WIN32)
    (void)path;
    (void)error;
    return true;
#else
    const auto parent = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
    const int dir = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) {
        const int failure = errno;
        if (error) *error = "published " + PathUtf8(path) + " but cannot open folder " + PathUtf8(parent) + ": " + std::generic_category().message(failure);
        return false;
    }
    int result;
    do { result = fsync(dir); } while (result != 0 && errno == EINTR);
    int failure = result == 0 ? 0 : errno;
    if (close(dir) != 0 && result == 0) { failure = errno; result = -1; }
    if (result != 0 && error) *error = "published " + PathUtf8(path) + " but cannot sync folder " + PathUtf8(parent) + ": " + std::generic_category().message(failure);
    return result == 0;
#endif
}

}  // namespace scene_publication

inline bool PublishSceneText(const std::filesystem::path& path, const std::string& text, std::string* error,
                             const larecomp::os::MoveHooks& hooks = {}) {
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) { if (error) *error = "cannot create scene folder " + scene_publication::PathUtf8(path.parent_path()) + ": " + ec.message(); return false; }
    const auto temp = larecomp::os::TempPathFor(path);
    if (!scene_publication::WriteExclusive(temp, text, error)) return false;
    if (!larecomp::os::Succeeded(larecomp::os::MoveIntoPlace(temp, path, error, {}, hooks))) {
        if (error) *error = "cannot publish " + scene_publication::PathUtf8(path) + ": " + *error;
        return false;
    }
    return scene_publication::SyncParent(path, error);
}

inline bool WriteSceneBackup(const std::filesystem::path& backup, const std::string& text, std::string* error,
                             const scene_publication::BackupHooks& hooks = {}) {
    std::error_code ec;
    if (backup.has_parent_path()) std::filesystem::create_directories(backup.parent_path(), ec);
    if (ec) { if (error) *error = "cannot create backup folder " + scene_publication::PathUtf8(backup.parent_path()) + ": " + ec.message(); return false; }
    const auto temp = larecomp::os::TempPathFor(backup);
    if (!scene_publication::WriteExclusive(temp, text, error)) return false;
    const auto result = hooks.move ? hooks.move(temp, backup, error) : scene_publication::MoveNoReplace(temp, backup, error);
    if (result == scene_publication::NoReplaceResult::kUnsupported) {
        const bool ok = scene_publication::WriteExclusive(backup, text, error);
        std::filesystem::remove(temp, ec);
        return ok && scene_publication::SyncParent(backup, error);
    }
    if (result == scene_publication::NoReplaceResult::kFailed) std::filesystem::remove(temp, ec);
    return result == scene_publication::NoReplaceResult::kMoved && scene_publication::SyncParent(backup, error);
}

template <typename Write>
bool BackupThenWriteScene(const std::filesystem::path& backup, const std::string& old_text, Write&& write, std::string* error,
                          const scene_publication::BackupHooks& hooks = {}) {
    if (!WriteSceneBackup(backup, old_text, error, hooks)) return false;
    write();
    return true;
}

}  // namespace mc::cinematic::director
