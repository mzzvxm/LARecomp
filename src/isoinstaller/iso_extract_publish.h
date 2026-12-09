#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <vector>

#include "os/file_replace.h"

namespace larecomp::iso_install {

inline constexpr size_t kIsoCopyChunkSize = 4 * 1024 * 1024;
inline constexpr char kIsoTempBase[] = ".larecomp-iso";
inline constexpr char kIsoDotfileTempBase[] = "_larecomp-iso";

struct IsoEntry {
  std::string path;
  uint64_t offset = 0;
  uint64_t size = 0;
};

inline void SweepStaleIsoTemps(const std::filesystem::path& folder) {
  constexpr auto age = std::chrono::hours(2);
  os::SweepStaleTemps(folder / kIsoTempBase, age, os::TempNamePattern::kProcessAndCounter);
  os::SweepStaleTemps(folder / kIsoDotfileTempBase, age, os::TempNamePattern::kProcessAndCounter);
}

namespace detail {

inline bool IsUnsafeIsoPath(std::string_view path) {
  // The ISO uses slash separators. Backslashes and colons also have special meaning on Windows.
  if (path.empty() || path.starts_with('/') || path.find_first_of("\\:") != std::string_view::npos) {
    return true;
  }
  size_t start = 0;
  while (start <= path.size()) {
    const size_t end = path.find('/', start);
    const auto component = path.substr(start, end == std::string_view::npos ? end : end - start);
    if (component.empty() || component == "." || component == "..") return true;
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
  return false;
}

struct ExtractTempCleanup {
  const std::filesystem::path& path;
  bool owned = false;

  ~ExtractTempCleanup() {
    if (owned) {
      std::error_code ignored;
      std::filesystem::remove(path, ignored);
    }
  }
};

}  // namespace detail

// The caller creates the destination directory and reuses its buffer for each entry.
// read_chunk takes an offset relative to the start of the entry and fills the whole span.
template <typename ReadChunk>
bool ExtractAndPublishFile(const std::filesystem::path& target, uint64_t size,
                           std::span<uint8_t> buffer, ReadChunk&& read_chunk,
                           std::atomic<uint64_t>& copied_bytes, std::string& error,
                           const os::MoveHooks& hooks = {}) {
  if (size != 0 && buffer.empty()) {
    error = "No buffer space to copy from the ISO.";
    return false;
  }

  // Use a short sibling name with a different first character from the target.
  const bool dotfile = target.filename().native().starts_with(std::filesystem::path::value_type('.'));
  const auto temp = os::UniqueTempPath(target.parent_path() / (dotfile ? kIsoDotfileTempBase : kIsoTempBase));
  // Declare cleanup first so the stream closes before its file is removed.
  detail::ExtractTempCleanup cleanup{temp};
  std::ofstream out(temp, std::ios::binary | std::ios::noreplace);
  if (!out) {
    error = "Unable to create a temporary file beside the destination.";
    return false;
  }
  cleanup.owned = true;

  uint64_t written = 0;
  while (written < size) {
    const auto chunk = buffer.first(static_cast<size_t>(std::min<uint64_t>(size - written, buffer.size())));
    if (!read_chunk(written, chunk)) {
      error = "Failed to read from the ISO.";
      return false;
    }
    out.write(reinterpret_cast<const char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
    if (out && hooks.after_temp_file_step) {
      hooks.after_temp_file_step(os::TempFileStep::kWrite, out, temp);
    }
    if (!out) {
      error = "Failed to write the temporary file.";
      return false;
    }
    written += chunk.size();
    copied_bytes.fetch_add(chunk.size(), std::memory_order_relaxed);
  }

  // close() flushes buffered bytes and reports stream and close errors.
  out.close();
  if (out && hooks.after_temp_file_step) {
    hooks.after_temp_file_step(os::TempFileStep::kClose, out, temp);
  }
  if (!out) {
    error = "Failed to close the temporary file.";
    return false;
  }

  auto move_options = os::kLargeFileMoveOptions;
  move_options.keep_temp_if_busy = true;
  const auto result = os::MoveIntoPlace(temp, target, &error, move_options, hooks);
  cleanup.owned = false;  // MoveIntoPlace has handled the temporary path.
  return os::Succeeded(result);
}

// Extract a parsed ISO directory through its reader. Validate every destination before sweeping or copying.
template <typename ReadAt>
bool ExtractIsoEntries(const std::filesystem::path& target_root, std::span<const IsoEntry> entries,
                       ReadAt&& read_at, std::atomic<uint64_t>& copied_bytes,
                       const std::function<void(std::string)>& update_status, std::string& error,
                       const os::MoveHooks& hooks = {}) {
  namespace fs = std::filesystem;
  std::unordered_set<fs::path> install_folders;
  for (const auto& entry : entries) {
    if (detail::IsUnsafeIsoPath(entry.path)) {
      error = "The ISO contains an unsafe file path.";
      return false;
    }
    install_folders.insert((target_root / fs::path(entry.path)).parent_path());
  }
  std::error_code ec;
  fs::create_directories(target_root, ec);
  if (ec) {
    error = "Unable to create the game directory: " + ec.message() +
            ". Enter another install directory and retry.";
    return false;
  }
  for (const auto& folder : install_folders) {
    SweepStaleIsoTemps(folder);
  }

  std::vector<uint8_t> buffer(kIsoCopyChunkSize);
  for (const auto& entry : entries) {
    if (update_status) update_status(entry.path);
    const auto target = target_root / fs::path(entry.path);
    fs::create_directories(target.parent_path(), ec);
    if (ec) {
      error = "Unable to create an install subdirectory: " + ec.message();
      return false;
    }
    const auto read_chunk = [&](uint64_t position, std::span<uint8_t> chunk) {
      return read_at(entry.offset + position, chunk);
    };
    if (!ExtractAndPublishFile(target, entry.size, buffer, read_chunk, copied_bytes, error, hooks)) {
      error = "Could not extract " + entry.path + ": " + error;
      return false;
    }
  }
  return true;
}

}  // namespace larecomp::iso_install
