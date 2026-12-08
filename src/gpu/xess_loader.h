#pragma once

#include <array>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

namespace mcla::gpu::xess {

enum class Verdict { kReady, kMissing, kWrongFile, kWrongVersion, kFailed, kUnavailable };

struct Status {
  Verdict verdict = Verdict::kUnavailable;
  std::string detail;
};

// SR, XeLL, then FG. Inspect also supports checking a separate installation.
using Statuses = std::array<Status, 3>;
Statuses Inspect(const std::filesystem::path& directory);
std::string Describe(const Statuses& statuses);
const Statuses& StartupStatus();
std::mutex& SrMutex();

namespace detail {

inline Status CheckVersion(std::string_view query, int result, std::string version,
                           std::string_view expected) {
  if (result != 0) {
    return {Verdict::kFailed, std::string(query) + " returned " + std::to_string(result)};
  }
  if (version != expected) {
    return {Verdict::kWrongVersion, "wrong version " + version + " (expected " + std::string(expected) + ")"};
  }
  return {Verdict::kReady, "present and right (" + version + ")"};
}

}  // namespace detail
}  // namespace mcla::gpu::xess
