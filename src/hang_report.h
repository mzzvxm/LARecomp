#pragma once
//
// The thread report of a hung close: when the close watchdog ends the process (larecomp_app.cpp, close_watchdog.h), the log says which thread was where.
//
// WHY. The watchdog can end a session with status 124, and its log used to hold the renderer's stage and a phase name and nothing else: no thread, no stack,
// and nobody to ask. A hang is a thread stuck in a wait, so the report lists every thread of the process with its name, its CPU time and a stack, and marks the
// thread that runs the close (the main thread: App::Shutdown runs on it).
//
// HOW IT RUNS. As the `before` hook of exitfast::EndAfterHang, on a thread of its own, never on the watcher (exit_fast.h: the watcher takes no lock a stuck thread
// may hold). The helper waits for it at most close_watchdog.h's kReportWaitMs and then goes on with the flush hooks without it; the process ends after kEndWaitMs
// whatever it is doing. A report that throws or, on Windows, faults ends only itself (guarded_call.h); one that is stuck (a lock the stuck thread holds) costs
// the hooks that long and nothing else, and a thread it has left suspended is let go by ResumeSuspended before the hooks run. The report is made in four steps, in
// this order, and the order is the safety:
//   1. BEFORE ANY THREAD IS SUSPENDED, everything that allocates or locks: the thread list, each thread opened, its name (GetThreadDescription allocates), its CPU
//      times, the module table. The report's memory is made now, once, in fixed arrays (kMaxThreads x kMaxFrames), and never freed.
//   2. THE CAPTURE, one thread at a time, never two: Suspend, Capture (the registers, then the unwind into the thread's prepared array), Resume. Resume runs on
//      every path (SuspendGuard: a thread that is not resumed would stay stopped while the report waits for a lock it holds). Between a suspend and its resume
//      nothing is called but Capture: no allocation, no log line, no module lookup (the loader lock), no dbghelp, no clock. The report's own thread and the
//      watcher are not suspended. A budget (Options::capture_ms, counted from the first suspend) stops the capture from starting another thread, main first so it is never the one left out.
//   3. EVERY THREAD RESUMED, the raw lines: id, name, CPU time, frames as module+offset from the module table of step 1 (no lookup).
//   4. SYMBOLS, only for what is left of the budget, on a thread of their own: dbghelp has a lock that the stuck thread may hold, so the report waits for
//      the symbols at most until the budget ends and logs the ones that were ready.
// Where a platform cannot suspend (Linux: /proc has the name, state, wait channel and system call without it), step 2 is skipped and step 1 reads them.
//
// No OS and no SDK in this header: Ops is the OS (hang_report_os.cpp), Sink is the log; hang_report_test.cpp runs the whole report on fakes that fail a
// planted allocation, log line or missed resume between a suspend and its resume.

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

#include "guarded_call.h"

namespace larecomp::hangreport {

inline constexpr int kMaxThreads = 256;
inline constexpr int kMaxFrames = 16;
inline constexpr int kMaxModules = 384;
inline constexpr int kMaxSymbols = 768;
inline constexpr size_t kNameBytes = 48;
inline constexpr size_t kModuleNameBytes = 40;
inline constexpr size_t kSymbolBytes = 112;
inline constexpr size_t kStateBytes = 16;
inline constexpr size_t kWaitBytes = 48;
inline constexpr size_t kSyscallBytes = 112;
inline constexpr size_t kLineBytes = 1536;

enum class Outcome : uint8_t {
  kNotTried = 0,    // the capture did not reach this thread
  kCaptured,        // suspended, read, resumed
  kNoStacks,        // the platform has no stack capture (Linux, macOS): what step 1 read is all there is
  kSelf,            // the report's own thread
  kWatcher,         // the close watchdog's watcher thread
  kOpenFailed,      // the thread could not be opened for a suspend
  kSuspendFailed,
  kContextFailed,   // suspended and resumed, but its registers could not be read
  kNoTime,          // the capture budget ended first
};

struct ThreadRow {
  uint32_t tid = 0;
  bool main = false;
  Outcome outcome = Outcome::kNotTried;
  uint8_t depth = 0;                 // frames[0..depth)
  uintptr_t os = 0;                  // the OS handle (0: none), owned by Ops
  uint64_t cpu_user_ms = 0;
  uint64_t cpu_kernel_ms = 0;
  char name[kNameBytes] = {};
  char state[kStateBytes] = {};      // Linux: the scheduler state letter
  char wait_channel[kWaitBytes] = {};  // Linux: /proc/<pid>/task/<tid>/wchan
  char syscall[kSyscallBytes] = {};  // Linux: /proc/<pid>/task/<tid>/syscall
  uint64_t frames[kMaxFrames] = {};
};

struct ModuleRow {
  uint64_t base = 0;
  uint64_t size = 0;
  char name[kModuleNameBytes] = {};
};

struct SymbolRow {
  uint64_t addr = 0;
  bool is_return = false;        // only ever seen as the return address of a frame after the first: the call may be the last instruction of its function, so look up addr - 1
  std::atomic<uint8_t> done{0};  // 0 not yet, 1 resolved (text), 2 no symbol
  char text[kSymbolBytes] = {};
};

// All of the report's memory. Made on the heap before the first suspend and never freed: a symbol worker that is stuck may still write to it while the process ends.
struct Report {
  ThreadRow rows[kMaxThreads];
  int rows_used = 0;
  int threads_seen = 0;  // the process' threads; more than rows_used when the list was cut at kMaxThreads
  ModuleRow modules[kMaxModules];
  int modules_used = 0;
  SymbolRow symbols[kMaxSymbols];
  int symbols_used = 0;
  uint32_t self_tid = 0;
  uint32_t watcher_tid = 0;
  uint32_t main_tid = 0;
  std::atomic<bool> symbols_finished{false};
  std::atomic<bool> symbols_stop{false};
  // The row whose thread is suspended right now (-1: none), set before the suspend and cleared after the resume: what ResumeSuspended reads when the report
  // is stuck inside the capture and another thread has to let that thread go.
  std::atomic<int> suspended_row{-1};
};

struct Options {
  int64_t budget_ms = 1500;   // the whole report
  int64_t capture_ms = 500;   // of it, the most the capture may run before it stops starting new threads
  uint32_t main_tid = 0;      // the thread that runs the close (0: unknown)
  uint32_t watcher_tid = 0;   // the watchdog's watcher thread, not suspended (0: none)
};

// The OS, and in the tests a fake. Only Capture and Resume may be called while a thread is suspended.
class Ops {
 public:
  virtual ~Ops() = default;

  // Non-null: this platform has no report; the text is what the log gets instead.
  virtual const char* Unsupported() const { return nullptr; }
  // True when threads are stopped to read their stacks. False: step 2 is skipped (everything was read by Describe).
  virtual bool SuspendsThreads() const = 0;
  virtual uint32_t CurrentThreadId() = 0;
  virtual int64_t NowMs() = 0;

  // STEP 1 (may allocate and lock).
  // The ids of this process' threads: up to `max` into `tids`; *total is how many there are. Returns how many were written.
  virtual int ListThreads(uint32_t* tids, int max, int* total) = 0;
  // Opens the thread (row.os) and fills the name, the CPU times and, where it has them, state, wait_channel and syscall. row.tid is set.
  virtual void Describe(ThreadRow& row) = 0;
  virtual void ListModules(Report& report) = 0;

  // STEP 2 (nothing may allocate, log or lock between Suspend and Resume).
  virtual bool Suspend(ThreadRow& row) = 0;
  // The suspended thread's registers and an unwind into row.frames / row.depth. False: no registers.
  virtual bool Capture(ThreadRow& row) = 0;
  virtual void Resume(ThreadRow& row) = 0;

  // After every thread is resumed.
  virtual void Close(ThreadRow& row) = 0;
  // STEP 4, on the symbol worker thread. text = "name+0xdisp", the offset from addr's own function (for a return address, `is_return`, the lookup is at addr - 1
  // and the offset still counts from the start of the function to addr); false: no symbol.
  virtual bool Symbolize(uint64_t addr, bool is_return, char* text, size_t cap) = 0;
};

class Sink {
 public:
  virtual ~Sink() = default;
  virtual void Line(const char* text) = 0;
};

// ---- formatting (pure) ----

class LineBuilder {
 public:
  LineBuilder(char* buffer, size_t capacity) : buffer_(buffer), capacity_(capacity) {
    if (capacity_) buffer_[0] = 0;
  }
#if defined(__GNUC__) || defined(__clang__)
  __attribute__((format(printf, 2, 3)))
#endif
  void Add(const char* format, ...) {
    if (used_ + 1 >= capacity_) return;
    va_list args;
    va_start(args, format);
    const int written = std::vsnprintf(buffer_ + used_, capacity_ - used_, format, args);
    va_end(args);
    if (written < 0) return;
    used_ += (static_cast<size_t>(written) < capacity_ - used_) ? static_cast<size_t>(written) : capacity_ - used_ - 1;
  }
  size_t size() const { return used_; }

 private:
  char* buffer_;
  size_t capacity_;
  size_t used_ = 0;
};

// The module that holds `addr` in the report's table, or null.
inline const ModuleRow* FindModule(const Report& report, uint64_t addr) {
  for (int i = 0; i < report.modules_used; ++i) {
    const ModuleRow& m = report.modules[i];
    if (addr >= m.base && addr - m.base < m.size) return &m;
  }
  return nullptr;
}

// "module+0xoffset", or "0xaddress" when no module of the table holds it.
inline void AddAddress(LineBuilder& line, const Report& report, uint64_t addr) {
  if (const ModuleRow* m = FindModule(report, addr)) {
    line.Add("%s+0x%llx", m->name[0] ? m->name : "?", static_cast<unsigned long long>(addr - m->base));
  } else {
    line.Add("0x%llx", static_cast<unsigned long long>(addr));
  }
}

inline const char* WhyNoStack(Outcome outcome) {
  switch (outcome) {
    case Outcome::kCaptured: return "";
    case Outcome::kNoStacks: return "no stack capture on this platform";
    case Outcome::kSelf: return "this is the report's own thread";
    case Outcome::kWatcher: return "this is the close watchdog's watcher thread";
    case Outcome::kOpenFailed: return "the thread could not be opened";
    case Outcome::kSuspendFailed: return "the thread could not be suspended";
    case Outcome::kContextFailed: return "the thread's registers could not be read";
    case Outcome::kNoTime: return "the capture budget ended before this thread";
    case Outcome::kNotTried: break;
  }
  return "not captured";
}

// One thread's raw line: "thread 1234 'name' [main] cpu 12 ms (user 10, kernel 2) ...: frame <- frame <- ..." (frames as module+offset).
inline size_t FormatThread(const Report& report, const ThreadRow& row, char* out, size_t capacity) {
  LineBuilder line(out, capacity);
  line.Add("thread %u '%s'%s cpu %llu ms (user %llu, kernel %llu)", row.tid, row.name[0] ? row.name : "?", row.main ? " [MAIN, runs the close]" : "",
           static_cast<unsigned long long>(row.cpu_user_ms + row.cpu_kernel_ms), static_cast<unsigned long long>(row.cpu_user_ms),
           static_cast<unsigned long long>(row.cpu_kernel_ms));
  if (row.state[0]) line.Add(", state %s", row.state);
  if (row.wait_channel[0]) line.Add(", wchan %s", row.wait_channel);
  if (row.syscall[0]) line.Add(", syscall %s", row.syscall);
  if (row.outcome == Outcome::kCaptured && row.depth > 0) {
    line.Add(": ");
    for (int i = 0; i < row.depth && i < kMaxFrames; ++i) {
      if (i) line.Add(" <- ");
      AddAddress(line, report, row.frames[i]);
    }
  } else if (row.outcome == Outcome::kCaptured) {
    line.Add(": no frames");
  } else if (row.outcome != Outcome::kNoStacks || row.main) {
    line.Add(": %s", WhyNoStack(row.outcome));
  }
  return line.size();
}

// The header line: how many threads, which one runs the close, the budget.
inline size_t FormatHeader(const Report& report, const Options& options, char* out, size_t capacity) {
  LineBuilder line(out, capacity);
  line.Add("%d thread(s) in the process", report.threads_seen);
  if (report.threads_seen > report.rows_used) line.Add(", %d listed (the list is cut at %d)", report.rows_used, kMaxThreads);
  if (report.main_tid) line.Add(", the main thread (it runs the close) is %u", report.main_tid);
  line.Add(", budget %lld ms", static_cast<long long>(options.budget_ms));
  return line.size();
}

// ---- the report ----

namespace detail {

// Resumes the thread on every way out of the capture of one thread, an exception included.
class SuspendGuard {
 public:
  SuspendGuard(Ops& ops, ThreadRow& row) : ops_(ops), row_(row) {}
  ~SuspendGuard() { ops_.Resume(row_); }
  SuspendGuard(const SuspendGuard&) = delete;
  SuspendGuard& operator=(const SuspendGuard&) = delete;

 private:
  Ops& ops_;
  ThreadRow& row_;
};

// Main first, then by id: the order of the rows, and of the capture, so that a budget never leaves the main thread out.
inline void OrderRows(Report& report) {
  for (int i = 1; i < report.rows_used; ++i) {
    ThreadRow moved = report.rows[i];
    int j = i;
    while (j > 0 && report.rows[j - 1].tid > moved.tid) {
      report.rows[j] = report.rows[j - 1];
      --j;
    }
    report.rows[j] = moved;
  }
  for (int i = 1; i < report.rows_used; ++i) {
    if (!report.rows[i].main) continue;
    ThreadRow main_row = report.rows[i];
    for (int j = i; j > 0; --j) report.rows[j] = report.rows[j - 1];
    report.rows[0] = main_row;
    break;
  }
}

// What the symbol worker needs, for guarded::Call.
struct SymbolWork {
  Report* report;
  Ops* ops;
};

inline void SymbolThunk(void* arg) {
  auto* work = static_cast<SymbolWork*>(arg);
  Report* shared = work->report;
  for (int s = 0; s < shared->symbols_used; ++s) {
    if (shared->symbols_stop.load(std::memory_order_acquire)) return;
    SymbolRow& row = shared->symbols[s];
    char buffer[kSymbolBytes] = {};
    const bool found = work->ops->Symbolize(row.addr, row.is_return, buffer, sizeof(buffer));
    if (found) std::memcpy(row.text, buffer, sizeof(row.text));
    row.done.store(found ? 1 : 2, std::memory_order_release);
  }
}

// What one capture needs, for guarded::Call (a plain function pointer and one argument).
struct CaptureCall {
  Ops* ops;
  ThreadRow* row;
  bool read;
};

inline void CaptureThunk(void* arg) {
  auto* call = static_cast<CaptureCall*>(arg);
  call->read = call->ops->Capture(*call->row);
}

// The capture budget (Options::capture_ms) counts from the first suspend, not from the start of the report: the main thread is first in the rows, so however long
// step 1 took, it is always captured.
inline void CaptureAll(Ops& ops, Report& report, const Options& options) {
  int64_t first_suspend_ms = -1;
  for (int i = 0; i < report.rows_used; ++i) {
    ThreadRow& row = report.rows[i];
    if (row.tid == report.self_tid) {
      row.outcome = Outcome::kSelf;
      continue;
    }
    if (report.watcher_tid && row.tid == report.watcher_tid) {
      row.outcome = Outcome::kWatcher;
      continue;
    }
    if (!row.os) {
      row.outcome = Outcome::kOpenFailed;
      continue;
    }
    if (first_suspend_ms >= 0 && ops.NowMs() - first_suspend_ms >= options.capture_ms) {
      row.outcome = Outcome::kNoTime;
      continue;
    }
    if (first_suspend_ms < 0) first_suspend_ms = ops.NowMs();
    report.suspended_row.store(i, std::memory_order_release);
    if (!ops.Suspend(row)) {
      report.suspended_row.store(-1, std::memory_order_release);
      row.outcome = Outcome::kSuspendFailed;
      continue;
    }
    bool read = false;
    {
      SuspendGuard resume(ops, row);  // the one way out of a suspended thread: it resumes after the call below, whether that returned, threw or faulted
      CaptureCall call{&ops, &row, false};
      read = guarded::Call(&CaptureThunk, &call) && call.read;  // a throw or (Windows) a fault in the unwind is this thread's failure, not the process'
    }
    report.suspended_row.store(-1, std::memory_order_release);
    row.outcome = read ? Outcome::kCaptured : Outcome::kContextFailed;
  }
}

inline int FindSymbolIndex(const Report& report, uint64_t addr) {
  for (int s = 0; s < report.symbols_used; ++s) {
    if (report.symbols[s].addr == addr) return s;
  }
  return 0;
}

inline void CollectSymbolAddresses(Report& report) {
  report.symbols_used = 0;
  for (int i = 0; i < report.rows_used; ++i) {
    const ThreadRow& row = report.rows[i];
    if (row.outcome != Outcome::kCaptured) continue;
    for (int f = 0; f < row.depth && f < kMaxFrames; ++f) {
      bool seen = false;
      for (int s = 0; s < report.symbols_used && !seen; ++s) seen = report.symbols[s].addr == row.frames[f];
      if (seen) {
        if (f == 0) report.symbols[FindSymbolIndex(report, row.frames[f])].is_return = false;  // also a first frame somewhere: a plain address
        continue;
      }
      if (report.symbols_used >= kMaxSymbols) return;
      report.symbols[report.symbols_used].addr = row.frames[f];
      report.symbols[report.symbols_used].is_return = f > 0;
      ++report.symbols_used;
    }
  }
}

inline const SymbolRow* FindSymbol(const Report& report, uint64_t addr) {
  for (int s = 0; s < report.symbols_used; ++s) {
    if (report.symbols[s].addr == addr) return &report.symbols[s];
  }
  return nullptr;
}

}  // namespace detail

// For a thread that is not the report's: lets go of the thread the report has suspended right now, if there is one. The report calls Resume on every way out of a
// capture, but not when it is itself stuck inside one (a GetThreadContext that waits, say); the close watchdog calls this when the report has not finished in its time
// (exit_fast.h EndAfterHang's `rescue`). Resuming a thread that is not suspended does nothing, so it does not matter that the report may do it again later.
inline void ResumeSuspended(Ops& ops, Report& report) {
  const int i = report.suspended_row.exchange(-1, std::memory_order_acq_rel);
  if (i < 0 || i >= report.rows_used) return;
  detail::CaptureCall call{&ops, &report.rows[i], false};
  (void)guarded::Call([](void* arg) {
    auto* c = static_cast<detail::CaptureCall*>(arg);
    c->ops->Resume(*c->row);
  }, &call);
}

// Runs the report. `ops` and `report` must stay alive for as long as the process may run (a symbol worker that is stuck is left behind): make both on the heap and
// never free them. Reads the clock through ops.NowMs, so a test can run it on a clock of its own.
inline void Run(Ops& ops, Report& report, const Options& options, Sink& sink) {
  const int64_t started = ops.NowMs();
  if (const char* note = ops.Unsupported()) {
    sink.Line(note);
    return;
  }
  char text[kLineBytes];

  // STEP 1: everything that allocates or locks, before the first suspend.
  report.self_tid = ops.CurrentThreadId();
  report.watcher_tid = options.watcher_tid;
  report.main_tid = options.main_tid;
  uint32_t tids[kMaxThreads];
  int total = 0;
  int listed = ops.ListThreads(tids, kMaxThreads, &total);
  if (listed < 0) listed = 0;
  if (listed > kMaxThreads) listed = kMaxThreads;
  report.rows_used = listed;
  report.threads_seen = total > listed ? total : listed;
  for (int i = 0; i < listed; ++i) {
    ThreadRow& row = report.rows[i];
    row = ThreadRow();
    row.tid = tids[i];
    row.main = options.main_tid && tids[i] == options.main_tid;
    ops.Describe(row);
  }
  detail::OrderRows(report);
  FormatHeader(report, options, text, sizeof(text));
  sink.Line(text);  // before the modules and the capture: if either stalls, this is what the log has
  ops.ListModules(report);

  // STEP 2: the capture.
  const bool suspends = ops.SuspendsThreads();
  if (suspends) {
    detail::CaptureAll(ops, report, options);
  } else {
    for (int i = 0; i < report.rows_used; ++i) {
      ThreadRow& row = report.rows[i];
      row.outcome = row.tid == report.self_tid ? Outcome::kSelf : Outcome::kNoStacks;
    }
  }
  const int64_t captured_at = ops.NowMs();
  int captured = 0, skipped = 0, failed = 0, late = 0;
  for (int i = 0; i < report.rows_used; ++i) {
    ThreadRow& row = report.rows[i];
    ops.Close(row);
    switch (row.outcome) {
      case Outcome::kCaptured: ++captured; break;
      case Outcome::kSelf:
      case Outcome::kWatcher:
      case Outcome::kNoStacks: ++skipped; break;
      case Outcome::kNoTime:
      case Outcome::kNotTried: ++late; break;
      default: ++failed; break;
    }
  }

  // STEP 3: every thread is running again: the raw lines.
  for (int i = 0; i < report.rows_used; ++i) {
    FormatThread(report, report.rows[i], text, sizeof(text));
    sink.Line(text);
  }
  {
    LineBuilder line(text, sizeof(text));
    line.Add("stacks: %d captured, %d not suspended (the report's own thread, the watcher, no capture on this platform), %d failed, %d not reached; capture took %lld ms",
             captured, skipped, failed, late, static_cast<long long>(captured_at - started));
    sink.Line(text);
  }

  // STEP 4: symbols, on a thread of their own, for what is left of the budget.
  if (captured == 0) return;
  detail::CollectSymbolAddresses(report);
  const int64_t deadline = started + options.budget_ms;
  if (report.symbols_used == 0) return;  // no frames at all
  if (ops.NowMs() >= deadline) {
    sink.Line("symbols: no time left in the budget; the frames above are module+offset");
    return;
  }
  try {
    auto* work = new detail::SymbolWork{&report, &ops};  // never freed: the worker may still run when the process ends
    std::thread([work]() {
      (void)guarded::Call(&detail::SymbolThunk, work);  // dbghelp faulting ends the lookups, not the process
      work->report->symbols_finished.store(true, std::memory_order_release);
    }).detach();
  } catch (...) {
    sink.Line("symbols: the symbol thread could not be started; the frames above are module+offset");
    return;
  }
  while (!report.symbols_finished.load(std::memory_order_acquire) && ops.NowMs() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  report.symbols_stop.store(true, std::memory_order_release);
  int resolved = 0, pending = 0;
  for (int s = 0; s < report.symbols_used; ++s) {
    const uint8_t state = report.symbols[s].done.load(std::memory_order_acquire);
    if (state == 1) ++resolved;
    if (state == 0) ++pending;
  }
  for (int i = 0; i < report.rows_used; ++i) {
    const ThreadRow& row = report.rows[i];
    if (row.outcome != Outcome::kCaptured || row.depth == 0) continue;
    bool any = false;
    for (int f = 0; f < row.depth && f < kMaxFrames && !any; ++f) {
      const SymbolRow* sym = detail::FindSymbol(report, row.frames[f]);
      any = sym && sym->done.load(std::memory_order_acquire) == 1;
    }
    if (!any) continue;
    LineBuilder line(text, sizeof(text));
    line.Add("thread %u '%s' symbols: ", row.tid, row.name[0] ? row.name : "?");
    for (int f = 0; f < row.depth && f < kMaxFrames; ++f) {
      if (f) line.Add(" <- ");
      const SymbolRow* sym = detail::FindSymbol(report, row.frames[f]);
      if (sym && sym->done.load(std::memory_order_acquire) == 1) {
        const ModuleRow* m = FindModule(report, row.frames[f]);
        line.Add("%s!%s", m && m->name[0] ? m->name : "?", sym->text);
      } else {
        AddAddress(line, report, row.frames[f]);
      }
    }
    sink.Line(text);
  }
  LineBuilder line(text, sizeof(text));
  line.Add("symbols: %d of %d address(es) resolved within the budget", resolved, report.symbols_used);
  if (pending > 0) line.Add("; %d were not ready (the symbol lookup is slow or blocked: its lock may be held by the stuck thread)", pending);
  sink.Line(text);
}

}  // namespace larecomp::hangreport
