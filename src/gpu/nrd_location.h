#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>

namespace mcla::gpu {

struct NrdLocation {
  std::filesystem::path directory;
  std::string key;

  // Explicit developer overrides still take precedence. Otherwise, use the
  // component made for this installed game, even when started by a shortcut.
  static std::optional<NrdLocation> Find(const std::filesystem::path& executable,
                                         const char* directory, const char* key) {
    if (directory || key) {
      if (!directory || !key || !*directory || !*key) return std::nullopt;
      return NrdLocation{std::filesystem::path(directory), key};
    }
    if (!executable.is_absolute()) return std::nullopt;
    auto component = executable.parent_path().parent_path() / "build" / "nrd";
    auto key_file = executable.parent_path() / "nrd-toolchain-key.txt";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(key_file, ec))) return std::nullopt;
    const auto size = std::filesystem::file_size(key_file, ec);
    if (ec || size < 64 || size > 66) return std::nullopt;
    std::ifstream file(key_file, std::ios::binary);
    std::string value;
    std::getline(file, value);
    if (!value.empty() && value.back() == '\r') value.pop_back();
    if (!file || value.size() != 64 || !std::ranges::all_of(value, [](char c) {
          return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        })) return std::nullopt;
    return NrdLocation{std::move(component), std::move(value)};
  }
};

}  // namespace mcla::gpu
