#include "nrd_component.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "settings_ui/sha256.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace mcla::gpu {
namespace {

using larecomp::settings_ui::Sha256;
namespace fs = std::filesystem;

#ifdef _WIN32
constexpr char kModuleName[] = "libNRD.dll";
#else
constexpr char kModuleName[] = "libNRD.so";
#endif
constexpr const char* kFiles[] = {
    kModuleName, "NRD-LICENSE.txt", "ShaderMake-LICENSE.txt", "ShaderMake-ThirdPartyLicenses.txt",
    "MathLib-LICENSE.txt", "DXC-LICENSE-LLVM.txt",
#ifdef _WIN32
    "DXC-LICENCE-MIT.txt", "DXC-LICENSE-MS.txt",
#endif
};

bool IsLowerHex(std::string_view text) {
  return std::ranges::all_of(text, [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

bool IsKey(std::string_view key) { return key.size() == 64 && IsLowerHex(key); }

std::string LocalMachineId() {
  char bytes[65]{};
#ifdef _WIN32
  HKEY key = nullptr;
  if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", 0,
                    KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) return {};
  DWORD size = sizeof(bytes);
  const auto result = RegGetValueA(key, nullptr, "MachineGuid", RRF_RT_REG_SZ, nullptr, bytes, &size);
  RegCloseKey(key);
  if (result != ERROR_SUCCESS || size < 2) return {};
  std::string id(bytes, size - 1);
#else
  std::ifstream file("/etc/machine-id", std::ios::binary);
  file.read(bytes, sizeof(bytes));
  if (!file.eof() || file.bad()) return {};
  std::string id(bytes, static_cast<size_t>(file.gcount()));
#endif
  constexpr std::string_view whitespace = " \t\r\n\f\v";
  const auto first = id.find_first_not_of(whitespace);
  if (first == std::string::npos) return {};
  id = id.substr(first, id.find_last_not_of(whitespace) - first + 1);
  std::erase(id, '-');
  for (char& c : id) {
    if (c >= 'A' && c <= 'F') c += 'a' - 'A';
  }
  if (id.size() != 32 || !IsLowerHex(id) || id.find_first_not_of('0') == std::string::npos) return {};
  return id;
}

bool ReadLocalFile(const fs::path& path, std::streamoff limit, std::string& bytes) {
  std::error_code ec;
  if (!fs::is_regular_file(fs::symlink_status(path, ec))) return false;
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  const auto size = file.tellg();
  if (size <= 0 || size > limit) return false;
  bytes.resize(static_cast<size_t>(size));
  file.seekg(0);
  return static_cast<bool>(file.read(bytes.data(), static_cast<std::streamsize>(bytes.size())));
}

bool CheckReceipt(const fs::path& directory, std::string_view toolchain_key, std::string& error) {
  std::string receipt;
  if (!ReadLocalFile(directory / "receipt.txt", 8192, receipt)) {
    error = "missing or invalid local component receipt";
    return false;
  }
  std::istringstream lines(receipt);
  std::string line;
  if (!std::getline(lines, line) || line != "larecomp-nrd-3") {
    error = "unsupported local component receipt";
    return false;
  }
  const auto machine = LocalMachineId();
  if (machine.empty()) {
    error = "could not read the local machine identifier";
    return false;
  }
  std::string path;
  if (!std::getline(lines, line) || !std::getline(lines, path) ||
      line != Sha256(std::string(toolchain_key) + '\n' + path + '\n' + machine)) {
    error = "local component key mismatch (build or machine)";
    return false;
  }
  const fs::path recorded(std::u8string(path.begin(), path.end()));
  std::error_code ec;
  if (!recorded.is_absolute() || !fs::equivalent(directory, recorded, ec)) {
    error = "local component directory does not match the receipt";
    return false;
  }
  std::string bytes;
  for (const char* name : kFiles) {
    if (!std::getline(lines, line) || line.size() < 64 || !IsKey(std::string_view(line).substr(0, 64)) ||
        std::string_view(line).substr(64) != std::string("  ") + name) {
      error = std::string("component receipt is missing a SHA-256 for ") + name;
      return false;
    }
    if (!ReadLocalFile(directory / name, 64 * 1024 * 1024, bytes)) {
      error = std::string("missing or invalid local component file ") + name;
      return false;
    }
    if (Sha256(bytes) != line.substr(0, 64)) {
      error = std::string("local component SHA-256 mismatch for ") + name;
      return false;
    }
  }
  if (receipt.back() != '\n' || lines.peek() != std::char_traits<char>::eof()) {
    error = "invalid local component receipt inventory";
    return false;
  }
  return true;
}

}  // namespace

std::shared_ptr<const NrdModule> NrdModule::OpenModule(const fs::path& directory,
                                                      std::string_view toolchain_key,
                                                      const Validator& validate, std::string& error) noexcept try {
  error.clear();
  if (!directory.is_absolute()) {
    error = "an absolute local component directory is required";
    return {};
  }
  if (!IsKey(toolchain_key) || !validate) {
    error = "an expected component build key and validator are required";
    return {};
  }
  std::error_code ec;
  if (!fs::is_directory(fs::symlink_status(directory, ec))) {
    error = "missing or invalid local component directory";
    return {};
  }
  const auto canonical = fs::canonical(directory, ec);
  if (ec) {
    error = "could not resolve the local component directory";
    return {};
  }
  if (!CheckReceipt(canonical, toolchain_key, error)) return {};

  const auto file = canonical / kModuleName;
  auto module = std::shared_ptr<NrdModule>(new NrdModule);
#ifdef _WIN32
  module->handle_ = LoadLibraryExW(file.c_str(), nullptr,
                                  LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!module->handle_) {
    const auto code = GetLastError();
    error = "could not open the local NRD library (Windows error " + std::to_string(code) + ")";
    return {};
  }
#else
  module->handle_ = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!module->handle_) {
    error = std::string("could not open the local NRD library: ") + dlerror();
    return {};
  }
#endif
  if (!validate(*module, error)) {
    if (error.empty()) error = "local NRD validation failed";
    return {};
  }
  return module;
} catch (...) {
  try {
    error = "could not read or validate the local NRD component";
  } catch (...) {
    // Keep the failure non-throwing even if the diagnostic cannot allocate.
    error.clear();
  }
  return {};
}

NrdModule::~NrdModule() {
  if (!handle_) return;
#ifdef _WIN32
  FreeLibrary(static_cast<HMODULE>(handle_));
#else
  dlclose(handle_);
#endif
}

NrdModule::Symbol NrdModule::Resolve(const char* name) const {
#ifdef _WIN32
  return reinterpret_cast<Symbol>(GetProcAddress(static_cast<HMODULE>(handle_), name));
#else
  return reinterpret_cast<Symbol>(dlsym(handle_, name));
#endif
}

}  // namespace mcla::gpu
