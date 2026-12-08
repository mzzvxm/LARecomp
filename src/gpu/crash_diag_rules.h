#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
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

namespace mcla::gpu::device_fault {

constexpr bool CrashDiagnosticsEnabled(std::string_view mode, bool previous_loss) {
  return mode == "on" || (mode == "auto" && previous_loss);
}

// A fixed lock file lets overlapping game processes serialize marker changes.
// Keep it in place so each process locks the same file, even after marker removal.
class LossMarkerLock {
 public:
  LossMarkerLock(std::filesystem::path path, std::error_code& error) {
    path += ".lock";
#if defined(_WIN32)
    handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle_ != INVALID_HANDLE_VALUE) {
      OVERLAPPED offset{};
      if (LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &offset)) {
        return;
      }
    }
    error.assign(static_cast<int>(GetLastError()), std::system_category());
#else
    fd_ = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd_ >= 0) {
      int result;
      do {
        result = flock(fd_, LOCK_EX);
      } while (result != 0 && errno == EINTR);
      if (result == 0) {
        return;
      }
    }
    error.assign(errno, std::generic_category());
#endif
  }

  ~LossMarkerLock() {
#if defined(_WIN32)
    if (handle_ != INVALID_HANDLE_VALUE) {
      CloseHandle(handle_);
    }
#else
    if (fd_ >= 0) {
      close(fd_);
    }
#endif
  }

  LossMarkerLock(const LossMarkerLock&) = delete;
  LossMarkerLock& operator=(const LossMarkerLock&) = delete;

 private:
#if defined(_WIN32)
  HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
  int fd_ = -1;
#endif
};

// Caller holds the marker lock. A zero-byte marker from older builds is valid.
inline std::optional<std::string> ReadLossMarker(const std::filesystem::path& marker,
                                                std::error_code& error) {
  if (!std::filesystem::exists(marker, error)) {
    return std::nullopt;
  }
  const auto size = std::filesystem::file_size(marker, error);
  if (error) {
    return std::nullopt;
  }
  if (size == 0) {
    return std::string{};
  }
  // The newest stamp always fits in the tail, even after repeated failed starts.
  const auto count = static_cast<std::streamoff>(std::min<uintmax_t>(size, 64));
  std::string tail(static_cast<size_t>(count), '\0');
  std::ifstream file(marker, std::ios::binary);
  if (!file.seekg(-count, std::ios::end).read(tail.data(), count)) {
    error = std::make_error_code(std::errc::io_error);
    return std::nullopt;
  }
  return tail;
}

inline std::optional<std::string> ObserveLossMarker(bool game_session,
                                                   const std::filesystem::path& marker,
                                                   std::error_code& error) {
  error.clear();
  if (!game_session || !std::filesystem::exists(marker, error)) {
    return std::nullopt;
  }
  const LossMarkerLock lock(marker, error);
  return error ? std::nullopt : ReadLossMarker(marker, error);
}

// Called at successful game renderer startup, irrespective of the selected mode.
inline bool RetireLossMarker(const std::filesystem::path& marker,
                             std::optional<std::string>& pending, bool lost,
                             std::error_code& error) {
  error.clear();
  const auto observed = std::exchange(pending, std::nullopt);
  if (!observed || lost) {
    return false;
  }
  const LossMarkerLock lock(marker, error);
  if (error || ReadLossMarker(marker, error) != observed) {
    return false;
  }
  return std::filesystem::remove(marker, error);
}

inline bool WriteLossMarker(const std::filesystem::path& marker) {
  if (marker.empty()) {
    return true;
  }
  std::error_code error;
  const LossMarkerLock lock(marker, error);
  if (error) {
    return false;
  }
#if defined(_WIN32)
  const auto pid = GetCurrentProcessId();
#else
  const auto pid = getpid();
#endif
  // Append so a failed write does not erase the previous marker. Include the
  // process and clock so removal and recreation cannot reuse the previous stamp.
  std::ofstream file(marker, std::ios::binary | std::ios::app);
  file << pid << ' ' << std::chrono::system_clock::now().time_since_epoch().count()
       << ' ' << std::chrono::steady_clock::now().time_since_epoch().count() << '\n';
  file.close();
  return static_cast<bool>(file);
}

}  // namespace mcla::gpu::device_fault
