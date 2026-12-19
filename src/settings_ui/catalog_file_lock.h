#pragma once

#include <filesystem>
#include <stdexcept>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace larecomp::settings_ui {

// Game writers normally take this separate lock because the catalog itself
// is atomically replaced. The lock file stays in place: unlinking it can
// split waiters across two locks. Startup and dump can fail open if creation
// of the lock is unavailable; they still refuse a busy lock.
class CatalogFileLock {
public:
    explicit CatalogFileLock(std::filesystem::path path) {
        path += ".lock";
#ifdef _WIN32
        handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            const auto error = GetLastError();
            busy_ = error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION;
        }
        if (handle_ != INVALID_HANDLE_VALUE &&
            !LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &overlapped_)) {
            const auto error = GetLastError();
            busy_ = error == ERROR_LOCK_VIOLATION || error == ERROR_IO_PENDING;
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
#else
        fd_ = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (fd_ >= 0 && flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            busy_ = errno == EWOULDBLOCK || errno == EAGAIN;
            close(fd_);
            fd_ = -1;
        }
#endif
    }
    CatalogFileLock(const CatalogFileLock&) = delete;
    CatalogFileLock& operator=(const CatalogFileLock&) = delete;
    ~CatalogFileLock() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) {
            UnlockFileEx(handle_, 0, 1, 0, &overlapped_);
            CloseHandle(handle_);
        }
#else
        if (fd_ >= 0) {
            flock(fd_, LOCK_UN);
            close(fd_);
        }
#endif
    }
    bool acquired() const {
#ifdef _WIN32
        return handle_ != INVALID_HANDLE_VALUE;
#else
        return fd_ >= 0;
#endif
    }
    bool busy() const { return !acquired() && busy_; }
    bool unavailable() const { return !acquired() && !busy_; }

private:
    bool busy_ = false;
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    OVERLAPPED overlapped_{};
#else
    int fd_ = -1;
#endif
};

// Prevent direct writes to the current Windows catalog during publication.
// Delete sharing is required by ReplaceFile: MoveFileEx over this file is
// refused, but ReplaceFile and POSIX-semantics renames can still replace it.
// Startup takes the separate catalog lock but does not take this guard.
class CatalogWriteGuard {
public:
    explicit CatalogWriteGuard(const std::filesystem::path& path) {
#ifdef _WIN32
        handle_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
        (void)path;
#endif
    }
    CatalogWriteGuard(const CatalogWriteGuard&) = delete;
    CatalogWriteGuard& operator=(const CatalogWriteGuard&) = delete;
    ~CatalogWriteGuard() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
#endif
    }
    bool acquired() const {
#ifdef _WIN32
        return handle_ != INVALID_HANDLE_VALUE;
#else
        return true;
#endif
    }
private:
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#endif
};

// The dump remains usable on filesystems where a separate lock cannot be
// created. A lock held by another process is a different matter.
inline void WithCatalogDumpLock(const std::filesystem::path& path, const auto& dump) {
    CatalogFileLock lock(path);
    if (lock.busy()) throw std::runtime_error("the settings catalog is busy");
    dump();
}

}  // namespace larecomp::settings_ui
