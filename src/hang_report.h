#pragma once
//
// The thread report: which thread of the process was where, for a hung close and for a frame that stopped advancing.
//
// WHY. A hang is a thread stuck in a wait, and the log of one used to hold the renderer's stage and a phase name and nothing else: no thread, no stack, and nobody to ask. The
// report lists every thread of the process with its name, its CPU time and a stack, and marks the thread the caller names (for the close: the main thread, which runs
// App::Shutdown; for a stalled frame: the thread that ticks the frame). Two callers use it, with words of their own (Words):
//   * the close watchdog, when it ends the process with status 124 (larecomp_app.cpp, close_watchdog.h): once, as the `before` hook of exitfast::EndAfterHang;
//   * the frame stall watchdog (stall_look.h, render_phases.cpp): at 6 s and at 12 s into a stall, in a process that goes on, so it runs more than once.
//
// HOW IT RUNS. On a thread of its own, never on a watcher (exit_fast.h: the watcher takes no lock a stuck thread may hold). The close's helper waits for it at most close_watchdog.h's
// kReportWaitMs and then goes on with the flush hooks without it; the process ends after kEndWaitMs whatever it is doing. A report that throws or, where the build has structured
// exceptions, faults ends only itself (guarded_call.h). The report is made in four steps, in this order, and the order is the safety:
//   1. BEFORE ANY THREAD IS SUSPENDED, everything that allocates or locks: the thread list, each thread opened, its name (GetThreadDescription allocates), its CPU
//      times, the module table. The report's memory is made once, in fixed arrays (kMaxThreads x kMaxFrames), never freed, and reset at the start of each run.
//   2. THE CAPTURE, one thread at a time, never two, on a capture thread of the report's own while the report's thread only waits: Suspend, Capture (the registers, then the
//      unwind into the thread's prepared array), Resume. Resume runs on every path (SuspendGuard: a thread that is not resumed would stay stopped while the report waits for a lock
//      it holds). Between a suspend and its resume nothing is called but Capture: no allocation, no log line, no module lookup (the loader lock), no dbghelp, no clock. The
//      threads of the close itself are not suspended: the report's own, the watcher, the helper that waits for the report and runs the hooks, and the rescue's. A budget
//      (Options::capture_ms, counted from the first suspend) stops the capture from starting another thread, main first so it is never the one left out. A capture that has not
//      finished capture_grace_ms after that budget (a GetThreadContext that waits, say) is given up on by the report itself: the thread it holds is resumed, the capture thread is
//      told to start nothing more, and the report goes on without the stacks. The give-up is one atomic step (Report::capture_state): the capture thread claims a thread before
//      it suspends it and the report takes the claim away when it gives up, so a suspend is never begun after the give-up, and a suspend that was already begun is resumed by
//      the capture thread as soon as it returns, without a capture. No run ends with a thread left suspended, a suspend that never returns excepted: that one is not a suspended
//      thread yet.
//   3. EVERY THREAD RESUMED, the raw lines: id, name, CPU time, frames as module+offset from the module table of step 1 (no lookup).
//   4. SYMBOLS, only for what is left of the budget, on a thread of their own: dbghelp has a lock that the stuck thread may hold, so the report waits for
//      the symbols at most until the budget ends and logs the ones that were ready.
// Where a platform cannot suspend (Linux: /proc has the name, state, wait channel and system call without it), step 2 is skipped and step 1 reads them.
//
// ONE REPORT AT A TIME. The capture thread and the symbol thread may outlive a run (a symbol lookup that never returns), and they write into the report's memory. A run that
// starts while an earlier run, or the capture thread of one, is still busy writes one line saying so and does nothing else. A run that starts while only the symbol thread of an
// earlier one is still busy (a lookup that never returns: a hung process is what the report is for) lists the threads and their stacks as usual and skips the names, with one
// line saying so: the symbol thread reads only the symbol table, which that run leaves alone (Report::TryBegin).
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

// "name+0xdisp" in `text` (`cap` bytes with the NUL). A name too long for the room is cut to make it ("..." at its end); the offset is never cut,
// it is what a report is read for.
inline void FormatSymbol(char* text, size_t cap, const char* name, uint64_t displacement) {
  if (cap == 0) return;
  char tail[24];
  const int tail_length = std::snprintf(tail, sizeof(tail), "+0x%llx", static_cast<unsigned long long>(displacement));
  const size_t tail_bytes = tail_length > 0 ? static_cast<size_t>(tail_length) : 0;
  const size_t room = cap > tail_bytes + 1 ? cap - 1 - tail_bytes : 0;
  size_t name_bytes = std::strlen(name);
  bool cut = false;
  if (name_bytes > room) {
    name_bytes = room;
    cut = true;
  }
  std::memcpy(text, name, name_bytes);
  if (cut && name_bytes >= 4) std::memcpy(text + name_bytes - 3, "...", 3);
  size_t length = name_bytes;
  for (size_t i = 0; i < tail_bytes && length + 1 < cap; ++i) text[length++] = tail[i];
  text[length] = 0;
}

enum class Outcome : uint8_t {
  kNotTried = 0,    // the capture did not reach this thread
  kCaptured,        // suspended, read, resumed
  kNoStacks,        // the platform has no stack capture (Linux, macOS): what step 1 read is all there is
  kSelf,            // the report's own thread
  kWatcher,         // the close watchdog's watcher thread
  kCloseThread,     // the close watchdog's helper (it waits for the report and runs the hooks) or its rescue's thread
  kOpenFailed,      // the thread could not be opened for a suspend
  kSuspendFailed,
  kContextFailed,   // suspended and resumed, but its registers could not be read
  kNoTime,          // the capture budget ended first
  kStuck,           // the capture of this thread did not finish in time: the report let the thread go and went on without its stack
  kGaveUp,          // the report gave up on the capture (or could not start it) before this thread
};

struct ThreadRow {
  uint32_t tid = 0;
  bool main = false;
  Outcome outcome = Outcome::kNotTried;
  uint8_t depth = 0;                 // frames[0..depth)
  uintptr_t os = 0;                  // the OS handle (0: none), owned by Ops
  uint64_t cpu_user_ms = 0;
  uint64_t cpu_kernel_ms = 0;
  uint8_t suspended_before = 0;      // how many suspends the thread already had when the report stopped it (Ops::Suspend sets it; 0: none, or not known)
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

// The words a caller wants in the lines. The defaults are the close's.
struct Words {
  const char* reason = nullptr;          // what this report is about, first in the header line ("frame stalled, first look"); null: nothing
  const char* main_tag = "MAIN";         // in brackets on the marked thread's line
  const char* main_name = "main thread"; // the marked thread, in the header line
  const char* main_role = "runs the close";  // what it does, after the tag and in the header line
  const char* watchdog = "close watchdog";   // whose watcher thread and own threads are left running
};

struct Options {
  int64_t budget_ms = 1500;   // the whole report
  int64_t capture_ms = 500;   // of it, the most the capture may run before it stops starting new threads
  int64_t capture_grace_ms = 250;  // after that, how much longer the report waits for a capture that is inside one thread before it resumes that thread and goes on without it
  int64_t capture_settle_ms = 50;  // and, when the capture was inside a suspend that had not returned yet (no thread to resume), how long it waits for that suspend to come back and be undone
  uint32_t main_tid = 0;      // the thread the report marks: the one that runs the close, or the one that ticks the frame (0: unknown)
  uint32_t watcher_tid = 0;   // the watchdog's watcher thread, not suspended (0: none)
  uint32_t helper_tid = 0;    // the thread that waits for the report and then runs the flush hooks (exit_fast.h EndAfterHang's helper), not suspended (0: none)
  // Asked before every suspend, for a thread of the close that may have started after the list of threads was made (the rescue's): true leaves it running. May be empty;
  // it is called on the capture thread with no thread suspended, and must take no lock.
  bool (*is_close_thread)(uint32_t tid) = nullptr;
  Words words;
};

// Report::capture_state once the run has given up on the capture.
inline constexpr int kCaptureGivenUp = -1;

// All of the report's memory. Made on the heap before the first suspend and never freed: a capture or symbol thread that is stuck may still write to it, at any time. One
// Report serves every run of a process, one at a time (TryBegin); Run resets it at the start of each.
class Ops;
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
  uint32_t helper_tid = 0;
  uint32_t main_tid = 0;
  std::atomic<bool> symbols_stop{false};
  // Where the capture thread is, for the run to give up on it in one atomic step. 2 * i: it has not begun row i (the rows below it have their verdict); 2 * i + 1: it has begun
  // row i (it may be inside the suspend, the capture or the resume of that thread); kCaptureGivenUp: the run has stopped it, and every step the capture thread takes from
  // then on fails: it suspends nothing, and writes no verdict. All the operations on it, and on suspended_row below, are sequentially consistent: the capture thread publishes
  // a suspend (suspended_row) and then reads this word, the run writes this word and then reads suspended_row, and one of the two always sees the other.
  std::atomic<int> capture_state{0};
  // The capture thread's verdict for each row it has finished (rows below capture_state / 2); the run copies them into the rows once the capture has ended or been given up
  // on, so a row's outcome has one writer. The capture thread never writes the rows' outcome itself.
  Outcome capture_outcome[kMaxThreads] = {};
  // Who ends the capture: the capture thread when it returns (kEndedByCapture) or the run when it gives up first (kEndedByRun), whichever sets it first, and the run only after
  // its rescue. The other one leaves the thread handles to the first: the run closes them when the capture ended, the capture thread closes them when the run gave up.
  std::atomic<uint8_t> capture_end{0};
  // Per row: the report's resume of that thread threw or faulted, so the thread may still be suspended. Written by whoever resumed it (the capture, the rescue), read by the
  // run's lines.
  std::atomic<uint8_t> resume_failed[kMaxThreads] = {};
  bool symbols_blocked = false;  // this run's: the symbol thread of an earlier run is still busy, so this one has no names (it reads and writes the symbol table of that thread's run)
  // The words of this run (Options::words), read by the formatting only; and what the capture thread needs of the run's options.
  Words words;
  Options options;
  std::atomic<Ops*> ops{nullptr};  // the Ops of the run in progress or of the last run: what RescueSuspendedThread resumes with
  // One run at a time. `running` is held from the start of Run to its end; the capture thread and the symbol thread (1 while one runs) may still be running when Run has
  // returned (a lookup that never returns) and write to this memory until they end. A run starts only when all three are clear.
  std::atomic<bool> running{false};
  std::atomic<int> capture_threads{0};
  std::atomic<int> symbol_threads{0};
  // The row whose thread the report has suspended and not yet resumed (-1: none): set once the suspend has worked (a thread the report did not suspend is never let go
  // by anyone), and taken by whoever resumes the thread, the report after its capture or ResumeSuspended when the report is stuck inside it. Whoever takes it resumes the
  // thread, once: the other finds it gone and does nothing, so one suspend is undone by one resume, never two.
  std::atomic<int> suspended_row{-1};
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
  // False: the thread could not be stopped. True: it is stopped, and row.suspended_before says how many suspends it already had (it may be stopped by a debugger or a
  // profiler too; the report's resume then takes it back to what it was).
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

// Why a thread has no stack, in words that fit the line: `watchdog` is Words::watchdog, whose watcher and own threads are left running.
inline void AddWhyNoStack(LineBuilder& line, Outcome outcome, const char* watchdog) {
  switch (outcome) {
    case Outcome::kCaptured: return;
    case Outcome::kNoStacks: line.Add("no stack capture on this platform"); return;
    case Outcome::kSelf: line.Add("this is the report's own thread"); return;
    case Outcome::kWatcher: line.Add("this is the %s's watcher thread", watchdog); return;
    case Outcome::kCloseThread: line.Add("this is a thread of the %s itself (its helper or its rescue), left running", watchdog); return;
    case Outcome::kOpenFailed: line.Add("the thread could not be opened"); return;
    case Outcome::kSuspendFailed: line.Add("the thread could not be suspended"); return;
    case Outcome::kContextFailed: line.Add("the thread's registers could not be read"); return;
    case Outcome::kNoTime: line.Add("the capture budget ended before this thread"); return;
    case Outcome::kStuck: line.Add("its capture did not finish in time: the report went on without its stack"); return;
    case Outcome::kGaveUp: line.Add("the report gave up on the capture before this thread"); return;
    case Outcome::kNotTried: break;
  }
  line.Add("not captured");
}

// One thread's raw line: "thread 1234 'name' [main] cpu 12 ms (user 10, kernel 2) ...: frame <- frame <- ..." (frames as module+offset).
inline size_t FormatThread(const Report& report, const ThreadRow& row, char* out, size_t capacity) {
  LineBuilder line(out, capacity);
  const Words& words = report.words;
  line.Add("thread %u '%s'", row.tid, row.name[0] ? row.name : "?");
  if (row.main) line.Add(" [%s, %s]", words.main_tag, words.main_role);
  line.Add(" cpu %llu ms (user %llu, kernel %llu)",
           static_cast<unsigned long long>(row.cpu_user_ms + row.cpu_kernel_ms), static_cast<unsigned long long>(row.cpu_user_ms),
           static_cast<unsigned long long>(row.cpu_kernel_ms));
  // (not for a thread whose capture the run gave up on: the capture thread may still be writing this, and the summary line says what the rescue found)
  if (row.suspended_before > 0 && row.outcome != Outcome::kStuck) line.Add(", already suspended %u time(s) when the report stopped it", static_cast<unsigned>(row.suspended_before));
  const char* const at = reinterpret_cast<const char*>(&row);
  const char* const first = reinterpret_cast<const char*>(report.rows);
  if (at >= first && at < first + sizeof(report.rows) && report.resume_failed[&row - report.rows].load(std::memory_order_acquire)) {  // a row of the report's own (tests may pass a copy)
    line.Add(", THE REPORT'S RESUME FAILED: the thread may still be suspended");
  }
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
    line.Add(": ");
    AddWhyNoStack(line, row.outcome, words.watchdog);
  }
  return line.size();
}

// The header line: what the report is about, how many threads, which one is marked, the budget.
inline size_t FormatHeader(const Report& report, const Options& options, char* out, size_t capacity) {
  LineBuilder line(out, capacity);
  const Words& words = report.words;
  if (words.reason && words.reason[0]) line.Add("%s: ", words.reason);
  line.Add("%d thread(s) in the process", report.threads_seen);
  if (report.threads_seen > report.rows_used) line.Add(", %d listed (the list is cut at %d)", report.rows_used, kMaxThreads);
  if (report.main_tid) line.Add(", the %s (it %s) is %u", words.main_name, words.main_role, report.main_tid);
  line.Add(", budget %lld ms", static_cast<long long>(options.budget_ms));
  return line.size();
}

// ---- the report ----

namespace detail {

// What a resume needs, for guarded::Call (a plain function pointer and one argument).
struct ResumeCall {
  Ops* ops;
  ThreadRow* row;
};

inline void ResumeThunk(void* arg) {
  auto* call = static_cast<ResumeCall*>(arg);
  call->ops->Resume(*call->row);
}

// Takes the right to resume row `index`, which the report holds suspended: true for the first taker (the report after its capture, or the rescue), false for the second,
// which must not resume it again.
inline bool TakeSuspended(Report& report, int index) {
  int expected = index;
  return report.suspended_row.compare_exchange_strong(expected, -1, std::memory_order_acq_rel);
}

// Resumes the thread on every way out of the capture of one thread, an exception included, unless the rescue took it first. The resume is guarded: one that throws or faults
// (after the mark is taken, so nobody else will try again) is written on the row, and the report's line for the thread says so.
class SuspendGuard {
 public:
  SuspendGuard(Ops& ops, Report& report, int index) : ops_(ops), report_(report), index_(index) {}
  ~SuspendGuard() {
    if (!TakeSuspended(report_, index_)) return;  // the rescue has let this thread go
    ThreadRow& row = report_.rows[index_];
    ResumeCall call{&ops_, &row};
    if (!guarded::Call(&ResumeThunk, &call)) report_.resume_failed[index_].store(1, std::memory_order_release);
  }
  SuspendGuard(const SuspendGuard&) = delete;
  SuspendGuard& operator=(const SuspendGuard&) = delete;

 private:
  Ops& ops_;
  Report& report_;
  int index_;
};

// The order of the rows, and of the capture, so that a budget leaves out what matters least: the marked thread, the game's own threads ("... XThread ..."), the rest, and
// the renderer's thread last: it is the busiest one, and a capture of it that does not finish ends the capture of everything after it.
inline int CaptureRank(const ThreadRow& row) {
  if (row.main) return 0;
  if (std::strstr(row.name, "XThread")) return 1;
  return std::strcmp(row.name, "larecomp gpu render") == 0 ? 3 : 2;
}

inline void OrderRows(Report& report) {
  for (int i = 1; i < report.rows_used; ++i) {
    ThreadRow moved = report.rows[i];
    const int rank = CaptureRank(moved);
    int j = i;
    while (j > 0) {
      const int before = CaptureRank(report.rows[j - 1]);
      if (before < rank || (before == rank && report.rows[j - 1].tid < moved.tid)) break;
      report.rows[j] = report.rows[j - 1];
      --j;
    }
    report.rows[j] = moved;
  }
}

// The symbol worker's body, for guarded::Call (the argument is the Report: it holds the Ops and the addresses).
inline void SymbolThunk(void* arg) {
  auto* shared = static_cast<Report*>(arg);
  Ops* ops = shared->ops.load(std::memory_order_acquire);
  for (int s = 0; s < shared->symbols_used; ++s) {
    if (shared->symbols_stop.load(std::memory_order_acquire)) return;
    SymbolRow& row = shared->symbols[s];
    char buffer[kSymbolBytes] = {};
    const bool found = ops->Symbolize(row.addr, row.is_return, buffer, sizeof(buffer));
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

// The capture thread's one step from `from` to `to` of Report::capture_state: false when the run has given up (the state is kCaptureGivenUp then): the capture thread leaves
// at once, and has done nothing the run did not see.
inline bool Step(Report& report, int from, int to) {
  int expected = from;
  return report.capture_state.compare_exchange_strong(expected, to);  // sequentially consistent: see Report::capture_state
}

// The capture budget (Options::capture_ms) counts from the first suspend, not from the start of the report: the main thread is first in the rows, so however long
// step 1 took, it is always captured. A thread is claimed (state 2 * i + 1) before it is suspended and the claim is the only way to a suspend: one the run has taken away
// (it gave up) fails the claim and nothing is suspended. The verdicts go to Report::capture_outcome, never to the rows.
inline void CaptureAll(Ops& ops, Report& report, const Options& options) {
  int64_t first_suspend_ms = -1;
  for (int i = 0; i < report.rows_used; ++i) {
    if (report.capture_state.load() == kCaptureGivenUp) return;  // only a short cut: the claim below is what decides
    ThreadRow& row = report.rows[i];
    Outcome passed_over = Outcome::kNotTried;
    if (row.tid == report.self_tid) {
      passed_over = Outcome::kSelf;
    } else if (report.watcher_tid && row.tid == report.watcher_tid) {
      passed_over = Outcome::kWatcher;
    } else if ((report.helper_tid && row.tid == report.helper_tid) || (options.is_close_thread && options.is_close_thread(row.tid))) {
      // The threads of the close itself: a thread that is suspended with a lock in its hand (the helper keeps one for an instant) would stop the close, not only the report.
      passed_over = Outcome::kCloseThread;
    } else if (!row.os) {
      passed_over = Outcome::kOpenFailed;
    } else if (first_suspend_ms >= 0 && ops.NowMs() - first_suspend_ms >= options.capture_ms) {
      passed_over = Outcome::kNoTime;
    }
    if (passed_over != Outcome::kNotTried) {
      report.capture_outcome[i] = passed_over;
      if (!Step(report, 2 * i, 2 * i + 2)) return;
      continue;
    }
    if (!Step(report, 2 * i, 2 * i + 1)) return;  // the run gave up while this thread was looked at: nothing is suspended
    if (first_suspend_ms < 0) first_suspend_ms = ops.NowMs();
    if (!ops.Suspend(row)) {
      report.capture_outcome[i] = Outcome::kSuspendFailed;
      if (!Step(report, 2 * i + 1, 2 * i + 2)) return;
      continue;
    }
    report.suspended_row.store(i);  // only now: a thread that was not suspended by this report is nobody's to let go
    bool read = false;
    {
      SuspendGuard resume(ops, report, i);  // the one way out of a suspended thread: it resumes after the call below, whether that returned, threw or faulted
      if (report.capture_state.load() == 2 * i + 1) {  // given up while the suspend was made: nothing to read, the guard lets the thread go
        CaptureCall call{&ops, &row, false};
        read = guarded::Call(&CaptureThunk, &call) && call.read;  // a throw or (where the build has structured exceptions) a fault in the unwind is this thread's failure, not the process'
      }
    }
    report.capture_outcome[i] = read ? Outcome::kCaptured : Outcome::kContextFailed;
    if (!Step(report, 2 * i + 1, 2 * i + 2)) return;  // given up while this thread was read: the run did not look at this row
  }
}

// The capture thread's body: the whole capture, where a throw or a fault ends only it (rows it did not reach stay not tried).
inline void CaptureAllThunk(void* arg) {
  auto* report = static_cast<Report*>(arg);
  CaptureAll(*report->ops.load(std::memory_order_acquire), *report, report->options);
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
      SymbolRow& symbol = report.symbols[report.symbols_used];
      symbol.addr = row.frames[f];
      symbol.is_return = f > 0;
      symbol.done.store(0, std::memory_order_relaxed);  // this memory served an earlier run
      symbol.text[0] = 0;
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

// What ResumeSuspended did.
enum class Rescue : uint8_t {
  kNothingSuspended,  // the report had no thread suspended (it never started, it was between two threads, or it had resumed it already)
  kResumed,           // the thread the report had suspended was resumed, once
  kResumeFailed,      // the resume threw or faulted; the thread may still be suspended
};
struct RescueResult {
  Rescue what = Rescue::kNothingSuspended;
  uint32_t tid = 0;               // the thread, when there was one
  uint8_t suspended_before = 0;   // the suspends it had before the report's (the resume takes it back to that number: it only undoes the report's own)
};

// For a thread that is not the report's: lets go of the thread the report has suspended right now, if there is one. The report resumes every thread it suspends, on every
// way out of a capture, but not when it is itself stuck inside one (a GetThreadContext that waits, say); the close watchdog calls this when the report has not finished in its
// time (exit_fast.h EndAfterHang's `rescue`). The thread is resumed once, by whoever takes the mark first (TakeSuspended), so a report that wakes up later does not resume it a
// second time and a thread that something else suspended (a debugger, the profiler) is never released: this undoes exactly the one suspend the report made.
inline RescueResult ResumeSuspended(Ops& ops, Report& report) {
  RescueResult result;
  const int i = report.suspended_row.exchange(-1);  // sequentially consistent: see Report::capture_state
  if (i < 0 || i >= report.rows_used) return result;
  ThreadRow& row = report.rows[i];
  result.tid = row.tid;
  result.suspended_before = row.suspended_before;
  detail::ResumeCall call{&ops, &row};
  if (guarded::Call(&detail::ResumeThunk, &call)) {
    result.what = Rescue::kResumed;
  } else {
    result.what = Rescue::kResumeFailed;
    report.resume_failed[i].store(1, std::memory_order_release);  // on the row too: its line says the thread may still be suspended
  }
  return result;
}

// Whether a run may start on a Report, and what held it back.
enum class Begin : uint8_t {
  kStarted,
  kRunning,       // another run is in progress
  kCaptureBusy,   // the capture thread of an earlier run has not ended
};

// Starts a run on `report`: refused (nothing is touched) while another run is in progress or the capture thread of an earlier one still writes to the memory; otherwise the
// report is reset for a run of `ops` with `options` and the caller holds it until the run's guard lets go. The symbol thread of an earlier run does not hold a run back: it
// reads only the symbol table, so that table (symbols, symbols_used, symbols_stop) is left alone while it lives and the run has no names (symbols_blocked).
inline Begin TryBegin(Report& report, Ops& ops, const Options& options) {
  if (report.running.exchange(true, std::memory_order_acq_rel)) return Begin::kRunning;
  if (report.capture_threads.load(std::memory_order_acquire) != 0) {
    report.running.store(false, std::memory_order_release);
    return Begin::kCaptureBusy;
  }
  report.symbols_blocked = report.symbol_threads.load(std::memory_order_acquire) != 0;
  report.rows_used = 0;
  report.threads_seen = 0;
  report.modules_used = 0;
  if (!report.symbols_blocked) {
    report.symbols_used = 0;
    report.symbols_stop.store(false, std::memory_order_relaxed);
  }
  report.self_tid = report.watcher_tid = report.helper_tid = report.main_tid = 0;
  report.capture_state.store(0);
  report.capture_end.store(0);
  for (int i = 0; i < kMaxThreads; ++i) {
    report.resume_failed[i].store(0, std::memory_order_relaxed);
    report.capture_outcome[i] = Outcome::kNotTried;  // the rows a capture that ended early did not reach
  }
  report.suspended_row.store(-1);
  report.options = options;
  report.words = options.words;
  report.ops.store(&ops, std::memory_order_release);
  return Begin::kStarted;
}

namespace detail {

// Clears `running` on every way out of a run, an exception included.
class RunGuard {
 public:
  explicit RunGuard(Report& report) : report_(report) {}
  ~RunGuard() { report_.running.store(false, std::memory_order_release); }
  RunGuard(const RunGuard&) = delete;
  RunGuard& operator=(const RunGuard&) = delete;

 private:
  Report& report_;
};

constexpr uint8_t kCaptureRunning = 0, kEndedByCapture = 1, kEndedByRun = 2;

// How a capture ended, for the run.
struct CaptureEnd {
  bool gave_up = false;          // the capture did not finish: the rows from done_rows on have no stack
  bool thread_started = true;
  bool run_closes = true;        // the run closes the thread handles (the capture ended, or never started); false: the capture thread does, when it ends
  int done_rows = 0;             // the rows whose verdict the capture thread had written when the run stopped it: Report::capture_outcome is final for them
  int in_flight = -1;            // the row the capture thread was in (suspend, capture or resume of that thread), or -1
  RescueResult let_go;           // what the run's resume of the thread it held did
};

// Runs the capture on a thread of its own and waits for it, at most Options::capture_ms + capture_grace_ms of real time (the capture's own budget runs on the Ops clock: a test
// may drive that one). The waiting thread only sleeps and reads atomics: it holds nothing a suspended thread could hold. A capture that has not finished then is given up on:
// the capture thread is stopped in one atomic step (the state word), the thread it holds is resumed here by the same one-resume rule as the close watchdog's rescue, and, when
// it was inside a suspend that had not returned yet, the run waits a moment (capture_settle_ms) for that suspend to come back and be undone by the capture thread. The thread
// handles are decided last, after the rescue, because the rescue uses one: whoever sets capture_end first closes them.
inline CaptureEnd CaptureWithRescue(Ops& ops, Report& report, const Options& options) {
  CaptureEnd end;
  report.capture_threads.fetch_add(1, std::memory_order_acq_rel);
  try {
    std::thread([shared = &report]() {
      (void)guarded::Call(&CaptureAllThunk, shared);
      uint8_t expected = kCaptureRunning;
      if (!shared->capture_end.compare_exchange_strong(expected, kEndedByCapture)) {  // the run gave up on it: it left the handles to this thread
        Ops& closing = *shared->ops.load(std::memory_order_acquire);
        for (int i = 0; i < shared->rows_used; ++i) closing.Close(shared->rows[i]);
      }
      shared->capture_threads.fetch_sub(1, std::memory_order_acq_rel);  // the last thing this thread does with the report
    }).detach();
  } catch (...) {
    report.capture_threads.fetch_sub(1, std::memory_order_acq_rel);
    end.thread_started = false;
    end.gave_up = true;
    return end;
  }
  const auto wait_for_the_thread = [&report](std::chrono::steady_clock::time_point limit) {
    while (report.capture_threads.load(std::memory_order_acquire) > 0) {
      if (std::chrono::steady_clock::now() >= limit) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  };
  const int64_t wait_ms = (options.capture_ms > 0 ? options.capture_ms : 0) + (options.capture_grace_ms > 0 ? options.capture_grace_ms : 0);
  if (wait_for_the_thread(std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms))) {
    end.done_rows = report.rows_used;  // it ended: its handles are the run's
    return end;
  }
  const int at = report.capture_state.exchange(kCaptureGivenUp);
  if (at == 2 * report.rows_used) {
    end.done_rows = report.rows_used;  // it had done every row and is only ending: not a give-up
  } else {
    end.gave_up = true;
    end.done_rows = at / 2;
    if (at % 2 == 1) end.in_flight = at / 2;
    end.let_go = ResumeSuspended(ops, report);
    if (end.in_flight >= 0 && end.let_go.what == Rescue::kNothingSuspended) {
      wait_for_the_thread(std::chrono::steady_clock::now() + std::chrono::milliseconds(options.capture_settle_ms > 0 ? options.capture_settle_ms : 0));
    }
  }
  uint8_t expected = kCaptureRunning;
  end.run_closes = !report.capture_end.compare_exchange_strong(expected, kEndedByRun);  // lost: the capture thread has ended, and the handles are the run's
  return end;
}

}  // namespace detail

// Runs the report. `ops` and `report` must stay alive for as long as the process may run (a capture or symbol thread that is stuck is left behind): make both on the heap and
// never free them. One Report serves every run, one at a time: a run that starts while an earlier one (or a thread of it) is still busy says so in one line and does nothing
// else. Reads the clock through ops.NowMs, so a test can run it on a clock of its own.
inline void Run(Ops& ops, Report& report, const Options& options, Sink& sink) {
  const int64_t started = ops.NowMs();
  if (const char* note = ops.Unsupported()) {
    sink.Line(note);
    return;
  }
  char text[kLineBytes];
  const Begin begin = TryBegin(report, ops, options);
  if (begin != Begin::kStarted) {
    LineBuilder line(text, sizeof(text));
    if (options.words.reason && options.words.reason[0]) line.Add("%s: ", options.words.reason);
    line.Add(begin == Begin::kRunning ? "thread report not started: another one is running"
                                      : "thread report not started: the capture of an earlier one has not ended");
    sink.Line(text);
    return;
  }
  detail::RunGuard running(report);

  // STEP 1: everything that allocates or locks, before the first suspend.
  report.self_tid = ops.CurrentThreadId();
  report.watcher_tid = options.watcher_tid;
  report.helper_tid = options.helper_tid;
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

  // STEP 2: the capture, on a thread of its own, which this thread waits for and, when it overruns, lets go of.
  const bool suspends = ops.SuspendsThreads();
  detail::CaptureEnd capture_end;
  if (suspends) {
    capture_end = detail::CaptureWithRescue(ops, report, options);
    // The verdicts are the capture thread's, and the run writes the rows': the capture thread may still be inside the row it was reading (its verdict is not looked at), and
    // writes none of the rows from there on.
    for (int i = 0; i < report.rows_used; ++i) {
      ThreadRow& row = report.rows[i];
      if (i < capture_end.done_rows) row.outcome = report.capture_outcome[i];
      else if (i == capture_end.in_flight) row.outcome = Outcome::kStuck;
      else row.outcome = Outcome::kGaveUp;
    }
  } else {
    for (int i = 0; i < report.rows_used; ++i) {
      ThreadRow& row = report.rows[i];
      row.outcome = row.tid == report.self_tid ? Outcome::kSelf : Outcome::kNoStacks;
    }
  }
  const bool gave_up = capture_end.gave_up;
  const RescueResult& let_go = capture_end.let_go;
  const int64_t captured_at = ops.NowMs();
  int captured = 0, skipped = 0, failed = 0, late = 0, resume_failed = 0;
  for (int i = 0; i < report.rows_used; ++i) {
    ThreadRow& row = report.rows[i];
    if (capture_end.run_closes) ops.Close(row);  // when the capture was given up on its thread closes them: it may still use a handle
    if (report.resume_failed[i].load(std::memory_order_acquire)) ++resume_failed;
    switch (row.outcome) {
      case Outcome::kCaptured: ++captured; break;
      case Outcome::kSelf:
      case Outcome::kWatcher:
      case Outcome::kCloseThread:
      case Outcome::kNoStacks: ++skipped; break;
      case Outcome::kNoTime:
      case Outcome::kGaveUp:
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
    line.Add("stacks: %d captured, %d not suspended (the report's own thread, the watcher, the %s's own threads, the helper and the rescue's, or no capture on this platform), %d failed, %d not reached; capture took %lld ms",
             captured, skipped, report.words.watchdog, failed, late, static_cast<long long>(captured_at - started));
    if (resume_failed > 0) line.Add("; %d thread(s) could not be resumed by the report", resume_failed);
    if (gave_up && !capture_end.thread_started) {
      line.Add("; the capture thread could not be started");
    } else if (gave_up) {
      line.Add("; the capture did not finish in time and was given up on");
      if (let_go.what == Rescue::kResumed) {
        line.Add(" (thread %u, which it had stopped, was resumed%s)", let_go.tid, let_go.suspended_before > 0 ? "; something else had stopped it too, and that stays" : "");
      } else if (let_go.what == Rescue::kResumeFailed) {
        line.Add(" (resuming thread %u threw or faulted: it may stay suspended)", let_go.tid);
      } else if (capture_end.in_flight >= 0) {
        line.Add(" (thread %u was inside a suspend that had not returned; the capture resumes it as soon as that returns, without reading it)", report.rows[capture_end.in_flight].tid);
      }
    }
    sink.Line(text);
  }

  // STEP 4: symbols, on a thread of their own, for what is left of the budget.
  if (captured == 0) return;
  if (report.symbols_blocked) {  // the symbol thread of an earlier report has not returned (a lookup that is stuck): its table is not ours to change, and a second lookup would wait behind it
    sink.Line("symbols: skipped, a symbol lookup of an earlier report has not returned; the frames above are module+offset");
    return;
  }
  detail::CollectSymbolAddresses(report);
  const int64_t deadline = started + options.budget_ms;
  if (report.symbols_used == 0) return;  // no frames at all
  if (ops.NowMs() >= deadline) {
    sink.Line("symbols: no time left in the budget; the frames above are module+offset");
    return;
  }
  report.symbol_threads.fetch_add(1, std::memory_order_acq_rel);
  try {
    std::thread([shared = &report]() {
      (void)guarded::Call(&detail::SymbolThunk, shared);  // dbghelp faulting ends the lookups, not the process
      shared->symbol_threads.fetch_sub(1, std::memory_order_acq_rel);  // the last thing this thread does with the report
    }).detach();
  } catch (...) {
    report.symbol_threads.fetch_sub(1, std::memory_order_acq_rel);
    sink.Line("symbols: the symbol thread could not be started; the frames above are module+offset");
    return;
  }
  while (report.symbol_threads.load(std::memory_order_acquire) > 0 && ops.NowMs() < deadline) {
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
