#pragma once

#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

// A private directory lets the host test runner invoke the state tests with no
// arguments. An explicitly supplied directory remains owned by the caller.
class OutputTestDirectory {
 public:
  OutputTestDirectory(int argc, char** argv, const char* name) {
    if (argc == 2) {
      path_ = argv[1];
      return;
    }
    if (argc != 1) return;
    std::error_code error;
    const auto parent = std::filesystem::temp_directory_path(error);
    if (error) return;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (unsigned suffix = 0; suffix < 32; ++suffix) {
      auto candidate = parent / (std::string(name) + "-" + std::to_string(stamp) + "-" +
                                 std::to_string(suffix));
      if (std::filesystem::create_directory(candidate, error)) {
        path_ = std::move(candidate);
        owned_ = true;
        return;
      }
      if (error && error != std::errc::file_exists) return;
    }
  }

  ~OutputTestDirectory() {
    if (owned_) {
      std::error_code error;
      std::filesystem::remove(path_, error);  // only if empty; never remove the caller's files
    }
  }
  OutputTestDirectory(const OutputTestDirectory&) = delete;
  OutputTestDirectory& operator=(const OutputTestDirectory&) = delete;
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
  bool owned_ = false;
};
