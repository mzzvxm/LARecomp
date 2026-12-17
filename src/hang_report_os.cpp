#include "hang_report_os.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00  // GetThreadDescription
#endif
#include <windows.h>

#include <dbghelp.h>
#include <psapi.h>
#include <tlhelp32.h>

#pragma comment(lib, "dbghelp.lib")  // MinGW links it by name in CMakeLists.txt
#elif defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif

namespace larecomp::hangreport {

namespace {

// Copies up to cap-1 bytes of `src`, cut at a UTF-8 character boundary, and ends it with a zero.
void CopyText(char* dst, size_t cap, const char* src) {
  if (!cap) return;
  size_t n = std::strlen(src);
  if (n >= cap) {
    n = cap - 1;
    while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) --n;
  }
  std::memcpy(dst, src, n);
  dst[n] = 0;
}

}  // namespace

#if defined(_WIN32)

namespace {

constexpr DWORD kThreadAccess = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION;

uint64_t FileTimeMs(const FILETIME& t) {
  return ((static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 10000;  // 100 ns units
}

class WindowsOps final : public Ops {
 public:
  bool SuspendsThreads() const override { return true; }
  uint32_t CurrentThreadId() override { return GetCurrentThreadId(); }
  int64_t NowMs() override { return static_cast<int64_t>(GetTickCount64()); }

  int ListThreads(uint32_t* tids, int max, int* total) override {
    int written = 0;
    int seen = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
      *total = 0;
      return 0;
    }
    const DWORD process = GetCurrentProcessId();
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry)) {
      do {
        if (entry.th32OwnerProcessID != process) continue;
        ++seen;
        if (written < max) tids[written++] = entry.th32ThreadID;
      } while (Thread32Next(snapshot, &entry));
    }
    CloseHandle(snapshot);
    *total = seen;
    return written;
  }

  void Describe(ThreadRow& row) override {
    HANDLE thread = OpenThread(kThreadAccess, FALSE, row.tid);
    row.os = reinterpret_cast<uintptr_t>(thread);  // null: kOpenFailed
    if (!thread) return;
    PWSTR description = nullptr;  // allocates: this is why Describe runs before the first suspend
    if (SUCCEEDED(GetThreadDescription(thread, &description)) && description) {
      char utf8[256] = {};
      const int n = WideCharToMultiByte(CP_UTF8, 0, description, -1, utf8, static_cast<int>(sizeof(utf8)) - 1, nullptr, nullptr);
      if (n > 0) CopyText(row.name, sizeof(row.name), utf8);
      LocalFree(description);
    }
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetThreadTimes(thread, &created, &exited, &kernel, &user)) {
      row.cpu_user_ms = FileTimeMs(user);
      row.cpu_kernel_ms = FileTimeMs(kernel);
    }
  }

  void ListModules(Report& report) override {
    report.modules_used = 0;
    // A real handle, not GetCurrentProcess(): the module list is then read from the process' memory and does not take the loader lock, which a stuck thread
    // may hold.
    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, GetCurrentProcessId());
    if (!process) return;
    HMODULE modules[kMaxModules];
    DWORD needed = 0;
    if (K32EnumProcessModulesEx(process, modules, sizeof(modules), &needed, LIST_MODULES_ALL)) {
      const int count = std::min<int>(static_cast<int>(needed / sizeof(HMODULE)), kMaxModules);
      for (int i = 0; i < count; ++i) {
        MODULEINFO info{};
        if (!K32GetModuleInformation(process, modules[i], &info, sizeof(info))) continue;
        ModuleRow& row = report.modules[report.modules_used];
        row.base = reinterpret_cast<uint64_t>(info.lpBaseOfDll);
        row.size = info.SizeOfImage;
        row.name[0] = 0;
        char name[MAX_PATH] = {};
        if (K32GetModuleBaseNameA(process, modules[i], name, sizeof(name) - 1)) CopyText(row.name, sizeof(row.name), name);
        ++report.modules_used;
      }
    }
    CloseHandle(process);
  }

  // From here to Resume: no allocation, no log, no lock the target may hold.
  bool Suspend(ThreadRow& row) override {
    const DWORD before = SuspendThread(reinterpret_cast<HANDLE>(row.os));  // the thread's suspend count before this one
    if (before == static_cast<DWORD>(-1)) return false;
    row.suspended_before = static_cast<uint8_t>(before < 255 ? before : 255);
    return true;
  }

  bool Capture(ThreadRow& row) override {
#if defined(__x86_64__) || defined(_M_X64)
    alignas(16) CONTEXT context;
    std::memset(&context, 0, sizeof(context));
    context.ContextFlags = CONTEXT_FULL;  // CONTEXT_CONTROL is not enough: the unwind restores callee-saved registers from the integer set
    if (!GetThreadContext(reinterpret_cast<HANDLE>(row.os), &context)) return false;
    int n = 0;
    // RtlLookupFunctionEntry and RtlVirtualUnwind read the modules' static unwind tables: the supported way to walk a suspended thread in this process (dbghelp
    // takes a lock the target may hold).
    while (n < kMaxFrames && context.Rip) {
      // After the first frame Rip is a return address: the function that made the call is the one that holds the address before it (a call that ends its function
      // would otherwise find the unwind data of the function behind it).
      const DWORD64 lookup = n == 0 ? context.Rip : context.Rip - 1;
      row.frames[n++] = context.Rip;
      DWORD64 image_base = 0;
      PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(lookup, &image_base, nullptr);
      if (!function) {
        // A function with no unwind data is a leaf that has not moved the stack pointer: its return address is at the top of the stack (the x64 convention). Only the
        // first frame can be one; anywhere else the walk ends here.
        if (n != 1) break;
        context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);  // a bad stack pointer faults here: the guard around Capture (guarded_call.h) ends the capture, the thread is resumed
        context.Rsp += sizeof(DWORD64);
        continue;
      }
      PVOID handler_data = nullptr;
      DWORD64 establisher = 0;
      const DWORD64 previous_sp = context.Rsp;
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, context.Rip, function, &context, &handler_data, &establisher, nullptr);
      if (context.Rsp <= previous_sp) break;  // the unwind data is wrong for this address: stop rather than spin
    }
    row.depth = static_cast<uint8_t>(n);
    return true;
#else
    (void)row;
    return false;
#endif
  }

  void Resume(ThreadRow& row) override { ResumeThread(reinterpret_cast<HANDLE>(row.os)); }

  void Close(ThreadRow& row) override {
    if (row.os) CloseHandle(reinterpret_cast<HANDLE>(row.os));
    row.os = 0;
  }

  bool Symbolize(uint64_t addr, bool is_return, char* text, size_t cap) override {
    // dbghelp is set up by the crash logger (SymInitialize at start); without it the call just fails.
    // A return address is looked up one byte earlier: a call that ends its function (a function that never returns) would otherwise name the function behind it.
    const uint64_t at = is_return ? addr - 1 : addr;
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256];
    std::memset(buffer, 0, sizeof(buffer));
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 255;
    DWORD64 displacement = 0;
    if (!SymFromAddr(GetCurrentProcess(), at, &displacement, symbol)) return false;
    std::snprintf(text, cap, "%s+0x%llx", symbol->Name, static_cast<unsigned long long>(displacement + (addr - at)));
    return true;
  }
};

}  // namespace

uint32_t CurrentThreadId() { return GetCurrentThreadId(); }

#elif defined(__linux__)

namespace {

// Reads up to cap-1 bytes of a /proc file, ends it with a zero and strips the trailing newline. False: not readable.
bool ReadProc(const char* path, char* out, size_t cap) {
  out[0] = 0;
  const int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  ssize_t n = read(fd, out, cap - 1);
  close(fd);
  if (n < 0) return false;
  out[n] = 0;
  while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == ' ')) out[--n] = 0;
  return true;
}

class LinuxOps final : public Ops {
 public:
  bool SuspendsThreads() const override { return false; }
  uint32_t CurrentThreadId() override { return static_cast<uint32_t>(syscall(SYS_gettid)); }
  int64_t NowMs() override {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
  }

  int ListThreads(uint32_t* tids, int max, int* total) override {
    int written = 0;
    int seen = 0;
    if (DIR* dir = opendir("/proc/self/task")) {
      while (const dirent* entry = readdir(dir)) {
        if (entry->d_name[0] < '0' || entry->d_name[0] > '9') continue;
        ++seen;
        if (written < max) tids[written++] = static_cast<uint32_t>(std::strtoul(entry->d_name, nullptr, 10));
      }
      closedir(dir);
    }
    *total = seen;
    return written;
  }

  void Describe(ThreadRow& row) override {
    char path[64];
    char text[512];
    std::snprintf(path, sizeof(path), "/proc/self/task/%u/comm", row.tid);
    if (ReadProc(path, text, sizeof(text))) CopyText(row.name, sizeof(row.name), text);
    std::snprintf(path, sizeof(path), "/proc/self/task/%u/stat", row.tid);
    if (ReadProc(path, text, sizeof(text))) {
      // "pid (comm) S ppid ... utime stime ...": the name may hold spaces and ')', so the fields start after the last ')'. State is field 3, utime 14, stime 15.
      if (const char* after = std::strrchr(text, ')')) {
        char state = 0;
        unsigned long long utime = 0, stime = 0;
        if (std::sscanf(after + 1, " %c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &state, &utime, &stime) == 3) {
          row.state[0] = state;
          row.state[1] = 0;
          const long ticks = sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100;
          row.cpu_user_ms = utime * 1000 / static_cast<unsigned long long>(ticks);
          row.cpu_kernel_ms = stime * 1000 / static_cast<unsigned long long>(ticks);
        }
      }
    }
    std::snprintf(path, sizeof(path), "/proc/self/task/%u/wchan", row.tid);
    if (ReadProc(path, text, sizeof(text))) CopyText(row.wait_channel, sizeof(row.wait_channel), text);
    std::snprintf(path, sizeof(path), "/proc/self/task/%u/syscall", row.tid);
    if (ReadProc(path, text, sizeof(text))) CopyText(row.syscall, sizeof(row.syscall), text);
  }

  void ListModules(Report& report) override { report.modules_used = 0; }
  bool Suspend(ThreadRow&) override { return false; }
  bool Capture(ThreadRow&) override { return false; }
  void Resume(ThreadRow&) override {}
  void Close(ThreadRow&) override {}
  bool Symbolize(uint64_t, bool, char*, size_t) override { return false; }
};

}  // namespace

uint32_t CurrentThreadId() { return static_cast<uint32_t>(syscall(SYS_gettid)); }

#else

namespace {

// macOS and the rest: no thread report (the names are cheap there, the stacks are not: task_for_pid rules). The line says so.
class NoReportOps final : public Ops {
 public:
  const char* Unsupported() const override { return "no thread report on this platform"; }
  bool SuspendsThreads() const override { return false; }
  uint32_t CurrentThreadId() override { return 0; }
  int64_t NowMs() override { return 0; }
  int ListThreads(uint32_t*, int, int* total) override {
    *total = 0;
    return 0;
  }
  void Describe(ThreadRow&) override {}
  void ListModules(Report& report) override { report.modules_used = 0; }
  bool Suspend(ThreadRow&) override { return false; }
  bool Capture(ThreadRow&) override { return false; }
  void Resume(ThreadRow&) override {}
  void Close(ThreadRow&) override {}
  bool Symbolize(uint64_t, bool, char*, size_t) override { return false; }
};

}  // namespace

uint32_t CurrentThreadId() { return 0; }

#endif

Ops& PlatformOps() {
#if defined(_WIN32)
  static Ops* ops = new WindowsOps();
#elif defined(__linux__)
  static Ops* ops = new LinuxOps();
#else
  static Ops* ops = new NoReportOps();
#endif
  return *ops;  // never destroyed
}

namespace {
// The report of this process and the Ops it runs on, once there is one: what RescueSuspendedThread looks at.
std::atomic<Ops*> g_ops{nullptr};
std::atomic<Report*> g_report{nullptr};
}  // namespace

void RunInThisProcess(const Options& options, Sink& sink, Ops* ops) {
  auto* report = new Report();  // never freed: a symbol worker that is stuck may still write to it
  Ops& use = ops ? *ops : PlatformOps();
  g_ops.store(&use, std::memory_order_release);
  g_report.store(report, std::memory_order_release);
  Run(use, *report, options, sink);
}

RescueResult RescueSuspendedThread() {
  Report* report = g_report.load(std::memory_order_acquire);
  Ops* ops = g_ops.load(std::memory_order_acquire);
  if (!report || !ops) return {};
  return ResumeSuspended(*ops, *report);
}

}  // namespace larecomp::hangreport
