#include "hang_report_os.h"

#include <algorithm>
#include <atomic>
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

#include "context_unwind.h"
#include "dbghelp_lock.h"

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

std::atomic<NameLookup> g_name_lookup{nullptr};

}  // namespace

void SetNameLookup(NameLookup lookup) { g_name_lookup.store(lookup, std::memory_order_release); }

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
    // The modules' static unwind tables (context_unwind.h): the supported way to walk a suspended thread in this process (dbghelp takes a lock the target may hold).
    const int n = UnwindContext(context, row.frames, kMaxFrames);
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
    // The executable's own names are asked first and without dbghelp's lock: they come from a file read at an offset (no state shared, no lock), so an address
    // they name keeps its name while the crash report, or a lookup that has not returned, holds dbghelp.
    if (const NameLookup own = g_name_lookup.load(std::memory_order_acquire)) {
      char name[256];
      uint64_t displacement = 0;
      switch (own(addr, is_return, name, sizeof(name), &displacement)) {
        case NameAnswer::kNamed:
          FormatSymbol(text, cap, name, displacement);
          return true;
        case NameAnswer::kNoName:
          return false;
        case NameAnswer::kNotMine:
          break;
      }
    }
    // dbghelp is set up by the crash logger (SymInitialize at start); without it the call just fails. It is single-threaded, and the crash report owns it while it writes:
    // a lookup that finds it taken gives up, so a crash during a report is written by itself.
    std::unique_lock<OwnedMutex> gate(DbghelpMutex(), std::try_to_lock);
    if (!gate.owns_lock()) return false;
    // A return address is looked up one byte earlier: a call that ends its function (a function that never returns) would otherwise name the function behind it.
    const uint64_t at = is_return ? addr - 1 : addr;
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256];
    std::memset(buffer, 0, sizeof(buffer));
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 255;
    DWORD64 displacement = 0;
    if (!SymFromAddr(GetCurrentProcess(), at, &displacement, symbol)) return false;
    FormatSymbol(text, cap, symbol->Name, displacement + (addr - at));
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
// The one report of this process, made the first time one runs and never freed (a capture or symbol thread that is stuck may write to it at any time), and reused by every
// later run: what RescueSuspendedThread looks at. A run that starts while an earlier one is busy is refused by Run itself (hang_report.h TryBegin).
std::atomic<Report*> g_report{nullptr};

Report& ProcessReport() {
  static Report* report = [] {
    auto* made = new Report();
    g_report.store(made, std::memory_order_release);
    return made;
  }();
  return *report;
}
}  // namespace

void RunInThisProcess(const Options& options, Sink& sink, Ops* ops) {
  Ops& use = ops ? *ops : PlatformOps();
  Run(use, ProcessReport(), options, sink);
}

RescueResult RescueSuspendedThread() {
  Report* report = g_report.load(std::memory_order_acquire);
  Ops* ops = report ? report->ops.load(std::memory_order_acquire) : nullptr;
  if (!report || !ops) return {};
  return ResumeSuspended(*ops, *report);
}

}  // namespace larecomp::hangreport
