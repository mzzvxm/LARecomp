#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>

#include "os/file_replace.h"

namespace larecomp::iso_install {

inline constexpr size_t kIsoCopyChunkSize = 4 * 1024 * 1024;
inline constexpr char kIsoTempBase[] = ".larecomp-iso";
inline constexpr char kIsoDotfileTempBase[] = "_larecomp-iso";

inline void SweepStaleIsoTemps(const std::filesystem::path& folder) {
  constexpr auto age = std::chrono::hours(2);
  os::SweepStaleTemps(folder / kIsoTempBase, age, os::TempNamePattern::kProcessAndCounter);
  os::SweepStaleTemps(folder / kIsoDotfileTempBase, age, os::TempNamePattern::kProcessAndCounter);
}

namespace detail {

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

  const auto result = os::MoveIntoPlace(temp, target, &error, {}, hooks);
  cleanup.owned = false;  // MoveIntoPlace has handled the temporary path.
  return os::Succeeded(result);
}

}  // namespace larecomp::iso_install
