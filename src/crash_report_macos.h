#pragma once

// Fatal signals are written without taking the logger's locks, which the
// interrupted thread may hold. The SDK's protected-page handler runs first.
#include "crash_report_util.h"
#include "rage_fatal_note.h"
#include "mc_engine/hooks/swf_string_pool_note.h"
#include "title_memory.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <fcntl.h>
#include <initializer_list>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <time.h>
#include <sys/ucontext.h>
#include <unistd.h>

namespace larecomp::crash::mac {

struct Report {
  int signal = 0;
  uint64_t pc = 0;
  uint64_t address = 0;
  uint64_t tid = 0;
  uint64_t pid = 0;
  int64_t seconds = 0;
  int millis = 0;
  int utc_offset = 0;
  const char* build = "";
  const char* executable = "";
  uint64_t image_base = 0;
  int64_t image_slide = 0;
  title_memory::Sample memory{};
  uint64_t frames[48]{};
  size_t frame_count = 0;
};

inline void Prefix(Text& text, const Report& report) {
  AppendTimestamp(text, report.seconds, report.millis, report.utc_offset);
  text.Str(" [error] [larecomp.crash] [t");
  text.Dec(static_cast<int64_t>(report.tid));
  text.Str("] ");
}

inline const char* SignalName(int sig) {
  switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    case SIGTRAP: return "SIGTRAP";
    default: return "unknown";
  }
}

// `fatal_note` is what the game's fatal-error routine said (rage_fatal_note.h); a test hands in its own.
inline void Format(Text& text, const Report& r, const rage_fatal::Note& fatal_note = rage_fatal::latest) {
  const bool is_abort = r.signal == SIGABRT;
  Prefix(text, r); text.Str(is_abort ? "!!! ABORT DETECTED !!! (abort())\n" : "!!! CRASH DETECTED !!!\n");
  Prefix(text, r); text.Str("Build: "); text.Str(r.build); text.Char('\n');
  Prefix(text, r); text.Str("Main image base: 0x"); text.Hex(r.image_base, 16);
  text.Str(" slide: "); text.Dec(r.image_slide); text.Char('\n');
  Prefix(text, r); title_memory::AppendSample(text, r.memory); text.Char('\n');
  {
    // What the game's own fatal-error routine said, when it was called. Built first: the line is only written when there is one.
    char fatal[rage_fatal::kLineBufferBytes];
    Text note(fatal, sizeof(fatal));
    if (fatal_note.Append(note)) {
      Prefix(text, r); text.Chars(note.data(), note.size()); text.Char('\n');
    }
  }
  {
    char pool[swf_pool::kLineBytes];
    Text note(pool, sizeof(pool));
    if (swf_pool::latest.Append(note)) {
      Prefix(text, r); text.Chars(note.data(), note.size()); text.Char('\n');
    }
  }
  if (!is_abort) {
    Prefix(text, r); text.Str("Code: 0x"); text.Hex(r.signal, 8);
    text.Str(" at address 0x"); text.Hex(r.pc, 16); text.Char('\n');
    if (r.signal == SIGSEGV || r.signal == SIGBUS) {
      Prefix(text, r); text.Str("Access violation: ? at 0x"); text.Hex(r.address, 16); text.Char('\n');
    }
  }
  Prefix(text, r); text.Str("Faulting instruction:\n");
  Prefix(text, r); text.Str("  PC 0x"); text.Hex(r.pc, 16); text.Char('\n');
  Prefix(text, r); text.Str("Stack trace:\n");
  if (!r.frame_count) {
    Prefix(text, r); text.Str("  <no stack available>\n");
  }
  for (size_t i = 0; i < r.frame_count && i < 48; ++i) {
    Prefix(text, r); text.Str("  #"); text.Dec(static_cast<int64_t>(i), 2, '0');
    text.Str(" 0x"); text.Hex(r.frames[i], 16); text.Str("  <no symbol>\n");
  }
  Prefix(text, r); text.Str("Signal: "); text.Str(SignalName(r.signal)); text.Str(" (");
  text.Dec(r.signal); text.Str(")\n");
  Prefix(text, r); text.Str("Thread: t"); text.Dec(static_cast<int64_t>(r.tid));
  text.Str("  process "); text.Dec(static_cast<int64_t>(r.pid)); text.Char('\n');
  if (r.executable && *r.executable) {
    Prefix(text, r); text.Str("Executable: "); text.Str(r.executable); text.Char('\n');
  }
}

using SdkReport = void (*)(int, siginfo_t*, void*);
struct State {
  std::atomic<int> log_fd{-1};
  std::atomic_flag reporting = ATOMIC_FLAG_INIT;
  std::atomic<bool> done{false};
  std::atomic<bool> flush_done{false};
  const char* build = "";
  char executable[1024]{};
  int utc_offset = 0;
  bool no_dialog = false;
  SdkReport sdk_report = nullptr;
  void (*flush)() = nullptr;
  uint64_t image_base = 0;
  int64_t image_slide = 0;
  int flush_pipe[2] = {-1, -1};
  bool flush_thread_ok = false;
  struct sigaction previous[NSIG]{};
  alignas(16) char altstack[256 * 1024]{};
  char report_buffer[8192]{};
  int probe_pipe[2] = {-1, -1};
};
inline State state;
static_assert(std::atomic<int>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);
inline thread_local volatile sig_atomic_t handling_signal = 0;

inline void SleepMs(long ms) {
  timespec delay{ms / 1000, (ms % 1000) * 1000000};
  while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {}
}

inline void* FlushMain(void*) {
  char request;
  for (;;) {
    const ssize_t n = read(state.flush_pipe[0], &request, 1);
    if (n < 0 && errno == EINTR) continue;
    if (n != 1) return nullptr;
    state.flush();
    state.flush_done.store(true, std::memory_order_release);
  }
}

inline void RequestFlush() {
  if (!state.flush_thread_ok) return;
  state.flush_done.store(false, std::memory_order_relaxed);
  const char request = 1;
  if (write(state.flush_pipe[1], &request, 1) != 1) return;
  for (int i = 0; i < 60 && !state.flush_done.load(std::memory_order_acquire); ++i) SleepMs(5);
}

inline bool SetLogFile(const char* path) {
  if (!path || !*path) return false;
  const int fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
  if (fd < 0) return false;
  // Keep old descriptors open: a concurrent signal may already be using one.
  state.log_fd.store(fd, std::memory_order_release);
  return true;
}

inline void WriteAll(int fd, const char* data, size_t size) {
  while (fd >= 0 && size) {
    const ssize_t n = write(fd, data, size);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return;
    data += n;
    size -= static_cast<size_t>(n);
  }
}

// The kernel copies the frame record to a pipe, returning EFAULT for an
// unreadable pointer instead of faulting again inside the crash handler.
inline void CaptureFrames(Report& report, uint64_t fp, uint64_t sp) {
  if (state.probe_pipe[0] < 0 || state.probe_pipe[1] < 0) return;
  while (report.frame_count < 48 && fp >= sp && fp - sp <= (uint64_t{16} << 20) && !(fp & 7)) {
    uint64_t pair[2]{};
    const ssize_t written = write(state.probe_pipe[1], reinterpret_cast<const void*>(fp), sizeof(pair));
    if (written <= 0) break;
    const ssize_t received = read(state.probe_pipe[0], pair, static_cast<size_t>(written));
    if (received != static_cast<ssize_t>(sizeof(pair)) || pair[1] < 4096) break;
    report.frames[report.frame_count++] = pair[1];
    if (pair[0] <= fp) break;
    fp = pair[0];
  }
}

inline void FatalSignal(int sig, siginfo_t* info, void* context) {
  if (handling_signal) _exit(128 + sig);  // This thread cannot finish its interrupted report.
  handling_signal = 1;
  if (state.reporting.test_and_set(std::memory_order_acquire)) {
    while (!state.done.load(std::memory_order_acquire)) SleepMs(5);
    _exit(128 + sig);
  }
  {
    alarm(5);
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    Report r;
    uint64_t frame_pointer = 0, stack_pointer = 0;
    r.signal = sig;
    r.address = info ? reinterpret_cast<uintptr_t>(info->si_addr) : 0;
#if defined(__aarch64__)
    if (context && static_cast<ucontext_t*>(context)->uc_mcontext) {
      const auto& regs = static_cast<ucontext_t*>(context)->uc_mcontext->__ss;
#if __DARWIN_OPAQUE_ARM_THREAD_STATE64
      r.pc = reinterpret_cast<uintptr_t>(regs.__opaque_pc);
      frame_pointer = reinterpret_cast<uintptr_t>(regs.__opaque_fp);
      stack_pointer = reinterpret_cast<uintptr_t>(regs.__opaque_sp);
#else
      r.pc = regs.__pc; frame_pointer = regs.__fp; stack_pointer = regs.__sp;
#endif
    }
#elif defined(__x86_64__)
    if (context && static_cast<ucontext_t*>(context)->uc_mcontext) {
      const auto& regs = static_cast<ucontext_t*>(context)->uc_mcontext->__ss;
      r.pc = regs.__rip; frame_pointer = regs.__rbp; stack_pointer = regs.__rsp;
    }
#endif
    pthread_threadid_np(nullptr, &r.tid);
    r.pid = static_cast<uint64_t>(getpid());
    r.seconds = now.tv_sec;
    r.millis = static_cast<int>(now.tv_nsec / 1000000);
    r.utc_offset = state.utc_offset;
    r.build = state.build;
    r.executable = state.executable;
    r.image_base = state.image_base;
    r.image_slide = state.image_slide;
    r.memory = title_memory::latest.Load();
    if (r.pc) r.frames[r.frame_count++] = r.pc;
    if (frame_pointer && stack_pointer) CaptureFrames(r, frame_pointer, stack_pointer);
    Text text(state.report_buffer, sizeof(state.report_buffer));
    Format(text, r);
    RequestFlush();
    const int fd = state.log_fd.load(std::memory_order_acquire);
    WriteAll(fd, text.data(), text.size());
    WriteAll(STDERR_FILENO, text.data(), text.size());
    if (state.sdk_report) state.sdk_report(sig, info, context);
    const auto& previous = state.previous[sig];
    if (previous.sa_handler != SIG_DFL && previous.sa_handler != SIG_IGN) {
      if (previous.sa_flags & SA_SIGINFO) previous.sa_sigaction(sig, info, context);
      else previous.sa_handler(sig);
    }
    state.done.store(true, std::memory_order_release);
  }
  if (state.no_dialog) _exit(128 + sig);
  struct sigaction action{};
  action.sa_handler = SIG_DFL;
  sigemptyset(&action.sa_mask);
  sigaction(sig, &action, nullptr);
  raise(sig);
}

inline bool Install(const char* build, const char* executable, int utc_offset,
                    bool no_dialog, SdkReport sdk_report, void (*flush)() = nullptr) {
  state.build = build;
  state.utc_offset = utc_offset;
  state.no_dialog = no_dialog;
  state.sdk_report = sdk_report;
  state.flush = flush;
  state.image_base = reinterpret_cast<uintptr_t>(_dyld_get_image_header(0));
  state.image_slide = _dyld_get_image_vmaddr_slide(0);
  if (flush && pipe(state.flush_pipe) == 0) {
    fcntl(state.flush_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(state.flush_pipe[1], F_SETFD, FD_CLOEXEC);
    fcntl(state.flush_pipe[1], F_SETFL, O_NONBLOCK);
    pthread_t thread;
    if (pthread_create(&thread, nullptr, &FlushMain, nullptr) == 0) {
      pthread_detach(thread);
      state.flush_thread_ok = true;
    }
  }
  CopyZ(state.executable, sizeof(state.executable), executable, CStrLen(executable));
  if (pipe(state.probe_pipe) != 0) state.probe_pipe[0] = state.probe_pipe[1] = -1;
  if (state.probe_pipe[0] >= 0) {
    for (int fd : state.probe_pipe) {
      fcntl(fd, F_SETFD, FD_CLOEXEC);
      fcntl(fd, F_SETFL, O_NONBLOCK);
    }
  }
  stack_t stack{};
  stack.ss_sp = state.altstack;
  stack.ss_size = sizeof(state.altstack);
  const bool stack_ok = sigaltstack(&stack, nullptr) == 0;
  struct sigaction action{};
  action.sa_sigaction = &FatalSignal;
  action.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&action.sa_mask);
  bool ok = stack_ok;
  // SIGTRAP: arm64 puts a trap (brk) after code the compiler takes for unreachable, as the game's fatal-error routine ends.
  for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP}) {
    if (sigaction(sig, &action, &state.previous[sig]) != 0) ok = false;
  }
  return ok;
}

}  // namespace larecomp::crash::mac
