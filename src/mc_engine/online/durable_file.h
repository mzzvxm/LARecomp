#pragma once

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace larecomp::online {
namespace durable_detail {

namespace fs = std::filesystem;

#ifdef LARECOMP_DURABLE_FILE_TEST
inline int fail_directory_sync_after = 0;
#endif

inline bool SyncDirectory(const fs::path& path) {
#ifdef LARECOMP_DURABLE_FILE_TEST
  if (fail_directory_sync_after > 0 && --fail_directory_sync_after == 0) return false;
#endif
#ifdef _WIN32
  (void)path;
  return true;
#else
  const fs::path dir = path.parent_path().empty() ? fs::path(".") : path.parent_path();
  const int fd = open(dir.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd < 0) return false;
  const bool ok = fsync(fd) == 0;
  return close(fd) == 0 && ok;
#endif
}

inline bool Replace(const fs::path& from, const fs::path& to) {
#ifdef _WIN32
  return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
  return rename(from.c_str(), to.c_str()) == 0;
#endif
}

// Write either memory or a copy of an existing file, then force its contents
// to stable storage before it can be made visible under the destination name.
inline bool WriteTemporary(const fs::path& tmp, const uint8_t* data, size_t size,
                           const fs::path* source, bool private_file) {
#ifdef _WIN32
  (void)private_file;  // Windows inherits the parent directory's ACL.
  HANDLE out = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (out == INVALID_HANDLE_VALUE) return false;
#else
  int out = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW,
                 private_file ? 0600 : 0666);
  if (out < 0) return false;
  if (private_file && fchmod(out, 0600) != 0) { close(out); return false; }
#endif
#ifdef _WIN32
  FILE* in = source ? _wfopen(source->c_str(), L"rb") : nullptr;
#else
  FILE* in = source ? std::fopen(source->c_str(), "rb") : nullptr;
#endif
  bool ok = !source || in;
  uint8_t buffer[65536];
  while (ok) {
    const uint8_t* block = data;
    size_t count = size;
    if (in) {
      count = std::fread(buffer, 1, sizeof(buffer), in);
      block = buffer;
      if (!count) { ok = std::feof(in) && !std::ferror(in); break; }
    } else if (!count) {
      break;
    }
    size_t offset = 0;
    while (ok && offset < count) {
#ifdef _WIN32
      const DWORD chunk = static_cast<DWORD>(std::min<size_t>(count - offset, 0x7fffffffu));
      DWORD n = 0;
      ok = WriteFile(out, block + offset, chunk, &n, nullptr) && n != 0;
#else
      const ssize_t n = write(out, block + offset, count - offset);
      if (n < 0 && errno == EINTR) continue;
      ok = n > 0;
#endif
      if (ok) offset += static_cast<size_t>(n);
    }
    if (!in) break;
  }
  if (in && std::fclose(in) != 0) ok = false;
#ifdef _WIN32
  if (ok) ok = FlushFileBuffers(out) != 0;
  if (!CloseHandle(out)) ok = false;
#else
  if (ok) ok = fsync(out) == 0;
  if (close(out) != 0) ok = false;
#endif
  if (!ok) { std::error_code ec; fs::remove(tmp, ec); }
  return ok;
}

}  // namespace durable_detail

// The .bak file is the previous complete version. If creating it fails, the
// current file is left untouched. Callers serialize writes to the same path.
inline bool DurableWrite(const std::filesystem::path& path, const uint8_t* data, size_t size,
                         bool private_file = false, bool keep_backup = true) {
  namespace fs = std::filesystem;
  using namespace durable_detail;
  fs::path tmp = path; tmp += ".tmp";
  fs::path backup = path; backup += ".bak";
  fs::path backup_tmp = backup; backup_tmp += ".tmp";
  if (!WriteTemporary(tmp, data, size, nullptr, private_file)) return false;
  std::error_code ec;
  const bool exists = fs::exists(path, ec);
  if (ec || (exists && keep_backup &&
             (!WriteTemporary(backup_tmp, nullptr, 0, &path, private_file) ||
              !Replace(backup_tmp, backup) || !SyncDirectory(path)))) {
    fs::remove(tmp, ec);
    fs::remove(backup_tmp, ec);
    return false;
  }
  if (!Replace(tmp, path)) { fs::remove(tmp, ec); return false; }
  if (SyncDirectory(path)) return true;
  if (!keep_backup) return false;
  // A failed directory flush comes after replacement. Restore the old file
  // before reporting failure, so callers can safely roll back memory and any
  // associated files. If restoration fails, stop before they delete anything.
  bool restored = false;
  if (exists) {
    restored = WriteTemporary(tmp, nullptr, 0, &backup, private_file) && Replace(tmp, path);
  } else {
    restored = fs::remove(path, ec) && !ec;
  }
  if (!restored) {
    std::fprintf(stderr, "cannot roll back failed file replacement: %s\n", path.string().c_str());
    std::fflush(stderr);
    std::_Exit(1);
  }
  SyncDirectory(path);
  return false;
}

inline bool DurableWrite(const std::filesystem::path& path, const std::string& text,
                         bool private_file = false, bool keep_backup = true) {
  return DurableWrite(path, reinterpret_cast<const uint8_t*>(text.data()), text.size(),
                      private_file, keep_backup);
}

inline bool DurableWrite(const std::filesystem::path& path, const std::vector<uint8_t>& data,
                         bool private_file = false, bool keep_backup = true) {
  return DurableWrite(path, data.data(), data.size(), private_file, keep_backup);
}

}  // namespace larecomp::online
