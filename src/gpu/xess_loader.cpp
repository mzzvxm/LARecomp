#include "xess_loader.h"

#ifdef LARECOMP_XESS_ENABLED
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include <memory>
#include <system_error>
#include <type_traits>

#include "xess_api.h"
#include "xess_pins.h"
#endif

namespace mcla::gpu::xess {

std::mutex& SrMutex() {
  static std::mutex mutex;
  return mutex;
}

namespace {

constexpr const char* kNames[] = {"libxess.dll", "libxell.dll", "libxess_fg.dll"};

#ifdef LARECOMP_XESS_ENABLED
struct UnloadModule {
  void operator()(HMODULE module) const { FreeLibrary(module); }
};
using Module = std::unique_ptr<std::remove_pointer_t<HMODULE>, UnloadModule>;

std::string WindowsError(DWORD error) {
  return "Windows error " + std::to_string(error) + ": " +
         std::system_category().message(static_cast<int>(error));
}

struct Hash {
  BCRYPT_ALG_HANDLE algorithm{};
  BCRYPT_HASH_HANDLE hash{};
  ~Hash() {
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
  }
};

Status CheckDigest(HANDLE file, std::string_view expected) {
  Hash sha;
  NTSTATUS error = BCryptOpenAlgorithmProvider(&sha.algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
  if (!error) error = BCryptCreateHash(sha.algorithm, &sha.hash, nullptr, 0, nullptr, 0, 0);
  std::array<unsigned char, 64 * 1024> buffer;
  while (!error) {
    DWORD size = 0;
    if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &size, nullptr)) {
      return {Verdict::kFailed, "could not read file (" + WindowsError(GetLastError()) + ")"};
    }
    if (!size) break;
    error = BCryptHashData(sha.hash, buffer.data(), size, 0);
  }
  std::array<unsigned char, 32> digest{};
  if (!error) error = BCryptFinishHash(sha.hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
  if (error) {
    return {Verdict::kFailed, "could not hash file (BCrypt status " + std::to_string(error) + ")"};
  }
  constexpr char hex[] = "0123456789abcdef";
  std::string actual;
  for (unsigned char byte : digest) {
    actual += hex[byte >> 4];
    actual += hex[byte & 15];
  }
  if (actual != expected) return {Verdict::kWrongFile, "wrong file (SHA-256 mismatch)"};
  return {Verdict::kReady, {}};
}

Status Open(const std::filesystem::path& path, std::string_view sha, Module& module) {
  // Hold the same path open without write or delete sharing through LoadLibraryExW.
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
      return {Verdict::kMissing, "missing"};
    }
    return {Verdict::kFailed, "could not open file (" + WindowsError(error) + ")"};
  }
  const std::unique_ptr<void, decltype(&CloseHandle)> close_file(file, &CloseHandle);
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(file, &info)) {
    return {Verdict::kFailed, "could not inspect file (" + WindowsError(GetLastError()) + ")"};
  }
  if (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) {
    return {Verdict::kWrongFile, "wrong file (expected a regular DLL)"};
  }
  Status status = CheckDigest(file, sha);
  if (status.verdict != Verdict::kReady) return status;

  // The component itself has an absolute path. Any DLLs Windows loads for it
  // must come from the system search directory or already be loaded.
  module.reset(LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  if (!module) return {Verdict::kFailed, "failed to load (" + WindowsError(GetLastError()) + ")"};
  return status;
}

template <typename Fn>
bool Resolve(const Module& module, const char* name, Fn& function, Status& status) {
  function = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(module.get(), name)));
  if (function) return true;
  status = {Verdict::kFailed, std::string("missing export ") + name + " (" + WindowsError(GetLastError()) + ")"};
  return false;
}

template <typename Version, typename Fn>
Status ReadVersion(Fn query, std::string_view name, std::string_view expected) {
  Version version{};
  const int result = query(&version);
  return detail::CheckVersion(name, result, std::to_string(version.major) + "." +
                                            std::to_string(version.minor) + "." +
                                            std::to_string(version.patch), expected);
}

struct Runtime {
  Module sr, ll, fg;
  SrApi sr_api;
  LlApi ll_api;
  FgApi fg_api;
  Statuses statuses;

  void Load(const std::filesystem::path& directory);
};

#define RESOLVE_XESS(name) if (!Resolve(module, #name, api.name, status)) return;
void Bind(const Module& module, SrApi& api, Status& status) {
  if (!Resolve(module, "xessGetVersion", api.xessGetVersion, status)) return;
  status = ReadVersion<xess_version_t>(api.xessGetVersion, "xessGetVersion", pins::kSrVersion);
  if (status.verdict != Verdict::kReady) return;
  LARECOMP_XESS_SR_EXPORTS(RESOLVE_XESS)
}

void Bind(const Module& module, LlApi& api, Status& status) {
  if (!Resolve(module, "xellGetVersion", api.xellGetVersion, status)) return;
  status = ReadVersion<xell_version_t>(api.xellGetVersion, "xellGetVersion", pins::kLlVersion);
  if (status.verdict != Verdict::kReady) return;
  LARECOMP_XESS_LL_EXPORTS(RESOLVE_XESS)
}

void Bind(const Module& module, FgApi& api, Status& status) {
  if (!Resolve(module, "xefgSwapChainGetVersion", api.xefgSwapChainGetVersion, status)) return;
  status = ReadVersion<xefg_swapchain_version_t>(api.xefgSwapChainGetVersion, "xefgSwapChainGetVersion",
                                                 pins::kFgVersion);
  if (status.verdict != Verdict::kReady) return;
  LARECOMP_XESS_FG_EXPORTS(RESOLVE_XESS)
}
#undef RESOLVE_XESS

template <typename Api>
void LoadComponent(const std::filesystem::path& path, std::string_view sha, Module& module,
                   Api& api, Status& status) {
  status = Open(path, sha, module);
  if (module) Bind(module, api, status);
  if (status.verdict != Verdict::kReady) module.reset();
}

void Runtime::Load(const std::filesystem::path& directory) {
  if (!directory.is_absolute()) {
    statuses.fill({Verdict::kFailed, "could not locate the executable directory"});
    return;
  }
  LoadComponent(directory / kNames[0], pins::kSrSha, sr, sr_api, statuses[0]);
  LoadComponent(directory / kNames[1], pins::kLlSha, ll, ll_api, statuses[1]);
  LoadComponent(directory / kNames[2], pins::kFgSha, fg, fg_api, statuses[2]);
}

Runtime LoadAtStartup() {
  Runtime runtime;
  std::wstring path(32768, L'\0');
  const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (size == 0 || size >= path.size()) {
    runtime.statuses.fill({Verdict::kFailed, "could not locate executable (" + WindowsError(GetLastError()) + ")"});
    return runtime;
  }
  path.resize(size);
  runtime.Load(std::filesystem::path(path).parent_path());
  return runtime;
}

const Runtime& GetRuntime() {
  static const Runtime runtime = LoadAtStartup();
  return runtime;
}
#endif

}  // namespace

Statuses Inspect(const std::filesystem::path& directory) {
#ifdef LARECOMP_XESS_ENABLED
  Runtime runtime;
  runtime.Load(directory);
  return std::move(runtime.statuses);
#else
  (void)directory;
  Statuses statuses;
#ifdef _WIN32
  statuses.fill({Verdict::kUnavailable, "not built with the XeSS SDK"});
#else
  statuses.fill({Verdict::kUnavailable, "requires Windows"});
#endif
  return statuses;
#endif
}

std::string Describe(const Statuses& statuses) {
  std::string line = "XeSS runtime";
  for (size_t i = 0; i < statuses.size(); ++i) {
    line += " | ";
    line += kNames[i];
    line += " ";
    line += statuses[i].detail;
  }
  return line;
}

const Statuses& StartupStatus() {
#ifdef LARECOMP_XESS_ENABLED
  return GetRuntime().statuses;
#else
  static const auto statuses = Inspect({});
  return statuses;
#endif
}

#ifdef LARECOMP_XESS_ENABLED
const SrApi* GetSrApi() {
  const Runtime& runtime = GetRuntime();
  return runtime.sr ? &runtime.sr_api : nullptr;
}

const LlApi* GetLlApi() {
  const Runtime& runtime = GetRuntime();
  return runtime.ll ? &runtime.ll_api : nullptr;
}

const FgApi* GetFgApi() {
  const Runtime& runtime = GetRuntime();
  return runtime.fg ? &runtime.fg_api : nullptr;
}
#endif

}  // namespace mcla::gpu::xess
