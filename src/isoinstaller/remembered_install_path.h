#pragma once

#include <climits>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "os/file_replace.h"
#include "os/utf8.h"

namespace larecomp::iso_install {

inline constexpr char kInstallPathFile[] = "game_install_path.txt";

inline std::filesystem::path ReadRememberedInstallPath(const std::filesystem::path& user_data_root,
                                                       std::string* why = nullptr) {
  if (why) why->clear();
  if (user_data_root.empty()) return {};
  const auto marker = user_data_root / kInstallPathFile;
  const auto reject = [why](const char* reason) -> std::filesystem::path {
    if (why) *why = reason;
    return {};
  };
  // A folder in the marker's place opens as a stream on Linux and reads as empty; refuse it as unreadable,
  // as Windows does when the open fails.
  std::error_code kind_ec;
  if (std::filesystem::is_directory(marker, kind_ec)) return reject("could not read the remembered install marker");
  std::ifstream input(marker, std::ios::binary);
  if (!input) {
    if (why) {
      std::error_code ec;
      const auto status = std::filesystem::symlink_status(marker, ec);
      if (ec != std::errc::no_such_file_or_directory && (ec || std::filesystem::exists(status))) {
        return reject("could not read the remembered install marker");
      }
    }
    return {};
  }
#ifdef _WIN32
  constexpr size_t max_native_path = 32766;  // UTF-16 units, excluding the terminator.
  constexpr size_t max_utf8_path = max_native_path * 3;
#else
  constexpr size_t max_native_path = PATH_MAX - 1;
  constexpr size_t max_utf8_path = max_native_path;
#endif
  // Leave room for a CR from CRLF and getline's terminator. Never use a truncated line.
  std::string utf8_path(max_utf8_path + 2, '\0');
  input.getline(utf8_path.data(), static_cast<std::streamsize>(utf8_path.size()));
  if (input.bad()) return reject("could not read the remembered install marker");
  if (input.fail() && !input.eof()) return reject("the remembered install path is too long");
  const size_t delimiter = input.eof() ? 0 : 1;
  utf8_path.resize(static_cast<size_t>(input.gcount()) - delimiter);
  if (delimiter && !utf8_path.empty() && utf8_path.back() == '\r') utf8_path.pop_back();
  if (utf8_path.empty() || utf8_path.find('\0') != std::string::npos) {
    return reject("the remembered install marker has no usable path");
  }
  if (!os::IsValidUtf8(utf8_path)) return reject("the remembered install marker has an invalid path");

  try {
    std::filesystem::path path(std::u8string(utf8_path.begin(), utf8_path.end()));
    if (path.native().size() > max_native_path) return reject("the remembered install path is too long");
    return path;
  } catch (const std::system_error&) {
    return reject("the remembered install marker has an invalid path");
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
