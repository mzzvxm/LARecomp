// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// A relay run as its own process on loopback, for tests that need more than one. Include it after
// relay_server.cpp, whose headers it uses. The relay's output goes to relay.log in its data folder.
#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace {

struct RelayChild {
  uint16_t port = 0;
  fs::path data_dir;
  fs::path log_path;
  std::string name;
  long long pid = -1;
#ifdef _WIN32
  HANDLE process = nullptr;
#else
  pid_t process = -1;
#endif
  bool exited = false;
  int exit_code = -1;

  ~RelayChild() { Kill(); }

  static std::wstring QuoteW(const std::wstring& s) { return L"\"" + s + L"\""; }

  bool Start(const fs::path& exe, uint16_t p, fs::path dir, const std::string& label) {
    port = p;
    data_dir = std::move(dir);
    name = label;
    log_path = data_dir / "relay.log";
    fs::create_directories(data_dir);
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE log_handle = CreateFileW(log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log_handle == INVALID_HANDLE_VALUE) return false;
    SetHandleInformation(log_handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    std::wstring cmd = QuoteW(exe.wstring()) + L" --bind 127.0.0.1 --port " +
                       std::to_wstring(port) + L" --data-dir " + QuoteW(data_dir.wstring());
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = log_handle;
    si.hStdError = log_handle;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                   nullptr, nullptr, &si, &pi);
    CloseHandle(log_handle);
    if (!ok) return false;
    CloseHandle(pi.hThread);
    process = pi.hProcess;
    pid = static_cast<long long>(pi.dwProcessId);
    return true;
#else
    const pid_t child = fork();
    if (child < 0) return false;
    if (child == 0) {
      int fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (fd < 0) fd = open("/dev/null", O_WRONLY);
      if (fd >= 0) {
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
      }
      // Do not pass the test's sockets (peers and listeners) on to the relay:
      // they would keep ports and descriptors alive in the child.
      long max_fd = sysconf(_SC_OPEN_MAX);
      if (max_fd < 0 || max_fd > 4096) max_fd = 4096;
      for (int other = STDERR_FILENO + 1; other < max_fd; ++other) close(other);
      std::vector<std::string> args = {exe.string(), "--bind", "127.0.0.1", "--port",
                                       std::to_string(port), "--data-dir", data_dir.string()};
      std::vector<char*> av;
      for (auto& a : args) av.push_back(a.data());
      av.push_back(nullptr);
      execv(exe.c_str(), av.data());
      _exit(127);
    }
    process = child;
    pid = child;
    return true;
#endif
  }

  int WaitExit(int timeout_ms) {
    if (exited) return exit_code;
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
      const auto elapsed =
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
#ifdef _WIN32
      if (process && WaitForSingleObject(process, 10) == WAIT_OBJECT_0) {
        DWORD code = 1;
        GetExitCodeProcess(process, &code);
        CloseHandle(process);
        process = nullptr;
        exited = true;
        exit_code = static_cast<int>(code);
        return exit_code;
      }
#else
      if (process > 0) {
        int status = 0;
        const pid_t r = waitpid(process, &status, WNOHANG);
        if (r == process) {
          process = -1;
          exited = true;
          exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : (128 + WTERMSIG(status));
          return exit_code;
        }
      }
#endif
      if (elapsed >= timeout_ms) return -999;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }

  bool SendSignal(int sig) {
#ifndef _WIN32
    if (process <= 0 || exited) return false;
    return kill(process, sig) == 0;
#else
    (void)sig;
    return false;
#endif
  }

  void Kill() {
    if (exited) return;
#ifdef _WIN32
    if (process) {
      TerminateProcess(process, 1);
      WaitForSingleObject(process, 2000);
      CloseHandle(process);
      process = nullptr;
    }
#else
    if (process > 0) {
      kill(process, SIGKILL);
      int status = 0;
      waitpid(process, &status, 0);
      process = -1;
    }
#endif
    exited = true;
  }
};

}  // namespace
