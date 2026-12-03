#pragma once

#include <chrono>
#include <filesystem>
#include <system_error>

namespace mc::cinematic::capture {

inline constexpr auto kTakeFileRetryWindow = std::chrono::milliseconds(500);

// Put a closed temporary file in place atomically. If replacement fails, leave it beside the destination for recovery.
std::error_code ReplaceTakeFile(const std::filesystem::path& temporary, const std::filesystem::path& destination);

}  // namespace mc::cinematic::capture
