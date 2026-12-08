#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "os/file_replace.h"

namespace larecomp::iso_install {

inline constexpr char kInstallPathFile[] = "game_install_path.txt";

inline std::filesystem::path ReadRememberedInstallPath(const std::filesystem::path& user_data_root,
                                                       std::string* why = nullptr) {
  if (why) why->clear();
  if (user_data_root.empty()) return {};
  const auto marker = user_data_root / kInstallPathFile;
  std::ifstream input(marker);
  if (!input) {
    if (why) {
      std::error_code ec;
      const auto status = std::filesystem::symlink_status(marker, ec);
      if (ec != std::errc::no_such_file_or_directory && (ec || std::filesystem::exists(status))) {
        *why = "could not read the remembered install marker";
      }
    }
    return {};
  }
  std::string utf8_path;
  if (!std::getline(input, utf8_path) || utf8_path.empty() || utf8_path.find('\0') != std::string::npos) {
    if (why) *why = input.bad() ? "could not read the remembered install marker"
                                 : "the remembered install marker has no usable path";
    return {};
  }
  try {
    return std::filesystem::path(std::u8string(utf8_path.begin(), utf8_path.end()));
  } catch (const std::filesystem::filesystem_error&) {
    if (why) *why = "the remembered install marker has an invalid path";
    return {};
  }
}

inline bool WriteRememberedInstallPath(const std::filesystem::path& user_data_root,
                                       const std::filesystem::path& game_root, std::string& why,
                                       const os::MoveHooks& hooks = {}) {
  if (user_data_root.empty()) {
    why = "user data directory is empty";
    return false;
  }
  if (game_root.empty()) {
    why = "game install directory is empty";
    return false;
  }
  const std::u8string utf8_path = game_root.u8string();
  return os::Succeeded(os::WriteFileReplacing(user_data_root / kInstallPathFile,
                                               utf8_path.data(), utf8_path.size(), &why, {}, hooks));
}

}  // namespace larecomp::iso_install
