// The Vulkan start guard: the AMD switchable-graphics layer switch and the child preflight
// (vulkan_start.h, vulkan_start_guard.h). See vulkan_start.h for why.

#include "vulkan_start_guard.h"

#if defined(_WIN32)

#include <cstring>
#include <cstdlib>
#include <format>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace mcla::gpu {

namespace {

std::wstring ExecutablePathWide() {
  std::wstring path(32768, L'\0');
  const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (length == 0 || length >= path.size()) return {};
  path.resize(length);
  return path;
}

std::wstring QuoteArgument(const std::wstring& text) {
  if (!text.empty() && text.find_first_of(L" \t\n\v\"") == std::wstring::npos) return text;
  std::wstring out = L"\"";
  for (wchar_t c : text) {
    if (c == L'"') out += L"\\\"";
    else out += c;
  }
  out += L'"';
  return out;
}

}  // namespace

bool ApplyVulkanStartEnvironment() {
  const char* existing = std::getenv(vulkan_start::kAmdSwitchableEnv);
  if (!vulkan_start::NeedsAmdSwitchableLayerDisable(existing)) return false;
  return _putenv_s(vulkan_start::kAmdSwitchableEnv, "1") == 0;
}

vulkan_start::ProbeStatus ProbeVulkanStartInChild(std::string* detail) {
  const auto fail_start = [detail](std::string text) {
    if (detail) *detail = std::move(text);
    return vulkan_start::ProbeStatus::kNotStarted;
  };
  const std::wstring wide_exe = ExecutablePathWide();
  if (wide_exe.empty()) return fail_start("this executable's path could not be read");
  const std::wstring flag = L"--" + std::wstring(vulkan_start::kChildProbeFlag,
                                                  vulkan_start::kChildProbeFlag +
                                                      std::strlen(vulkan_start::kChildProbeFlag));
  std::wstring command = QuoteArgument(wide_exe) + L" " + flag;
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(wide_exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, nullptr, &startup, &process)) {
    return fail_start(std::format("the check process could not be started (Windows error {})", GetLastError()));
  }
  const DWORD waited = WaitForSingleObject(process.hProcess, static_cast<DWORD>(vulkan_start::kProbeTimeoutMs));
  if (waited == WAIT_TIMEOUT) {
    TerminateProcess(process.hProcess, 1);
    WaitForSingleObject(process.hProcess, 5000);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (detail) *detail = "timed out";
    return vulkan_start::ProbeStatus::kTimedOut;
  }
  DWORD code = 0;
  const bool got_code = GetExitCodeProcess(process.hProcess, &code) != FALSE;
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  if (!got_code) return fail_start("the check process exit code could not be read");
  if (detail) *detail = std::format("exit 0x{:08X}", static_cast<uint32_t>(code));
  return vulkan_start::ClassifyProbe(static_cast<int>(code), false, false);
}

}  // namespace mcla::gpu

#endif  // _WIN32
