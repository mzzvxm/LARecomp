// Check of the thread report a hung close writes (hang_report.h, hang_report_os.cpp). A program of its own: it needs no game, no renderer and no ReXGlue, and exits 0
// when every check holds.
//
// Two parts:
//   * THE REPORT ON FAKE THREADS. A fake operating system (FakeOps) counts what the report does while a thread is suspended and fails on anything but the capture itself:
//     an allocation (the program replaces operator new and counts per thread), a log line, any other call, a second suspend, a resume that does not come. The same
//     fake, told to do each of those on purpose (a planted capture), must report a violation: that is what shows the check has teeth. The caps, the order, the lines, the
//     budget, a symbol lookup that never returns, a platform that cannot suspend and one with no report are checked on it too. A capture that faults (Windows: an
//     access violation, skipped where the build cannot contain one), one that never returns while its thread is suspended (another thread lets that thread go), the
//     capture budget counted from the first suspend, and return addresses looked up one byte earlier are checked on it as well.
//   * THE REAL THING ON THIS MACHINE'S OWN THREADS: a named thread parked in a known function shows up with its name and (Windows) a stack that starts in this
//     program; no thread is left suspended afterwards.
//
//   cmake --build <build dir> --target larecomp_hang_report_test, then run <build dir>/larecomp_hang_report_test (exit 0 = passed).

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00  // SetThreadDescription
#endif
#include <malloc.h>
#include <windows.h>

#include <dbghelp.h>
#include <tlhelp32.h>
#elif defined(__linux__)
#include <pthread.h>
#endif

#include "guarded_call.h"
#include "hang_report.h"
#include "hang_report_os.h"

using namespace larecomp::hangreport;

// ---- allocation counting: every allocation of the calling thread ----
namespace {
thread_local size_t t_allocations = 0;
}
void* operator new(size_t size) {
  ++t_allocations;
  if (void* p = std::malloc(size ? size : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what.c_str());
  }
}

bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// ---- the fake operating system ----

enum class Plant { kNone, kAllocate, kLogLine, kOtherCall, kThrowAfterWork };

int* volatile g_planted_allocation = nullptr;

struct FakeThread {
  uint32_t tid = 0;
  const char* name = "";
  uint64_t user_ms = 0;
  uint64_t kernel_ms = 0;
  int depth = 0;
  uint64_t frames[40] = {};
  bool no_handle = false;
  bool suspend_fails = false;
  bool context_fails = false;
  bool throws = false;
  bool faults = false;  // the capture touches memory that is not there (an unwind through a bad frame)
  bool stalls = false;  // the capture never returns until the test lets it
  uint8_t suspended_before = 0;  // what the thread's suspend count was before the report's suspend (somebody else had stopped it already)
  bool resume_throws = false;
  const char* state = "";
  const char* wait_channel = "";
  const char* syscall = "";
};

class CollectSink;

class FakeOps final : public Ops {
 public:
  std::vector<FakeThread> threads;
  std::vector<ModuleRow> modules;
  bool suspends = true;
  const char* unsupported = nullptr;
  uint32_t self_tid = 9000;
  bool virtual_clock = true;
  int64_t clock = 0;
  int64_t clock_step_per_suspend = 0;
  int64_t clock_step_per_describe = 0;  // a step 1 that takes long
  Plant plant = Plant::kNone;
  CollectSink* sink = nullptr;
  int64_t symbol_delay_ms = 0;
  bool symbols_block_forever = false;
  bool symbols_resolve = true;
  int symbols_misbehave = 0;  // 1: the lookup throws, 2: it touches memory that is not there
  bool tolerate_late_resume = false;  // a second Resume of a thread that is already running is allowed (another thread let it go, then the report did)

  // what the checks read
  std::mutex symbol_mutex;
  std::vector<std::pair<uint64_t, bool>> symbol_requests;  // (address, is_return), in the order they were asked
  std::atomic<bool> stall_entered{false};
  std::mutex stall_mutex;
  std::condition_variable stall_cv;
  bool stall_release = false;
  std::thread::id suspender;  // the thread that did the last Suspend
  uint32_t suspended_tid = 0;  // 0: none
  int suspend_calls = 0;     // asked for
  int suspends_done = 0;     // that worked
  int resume_calls = 0;
  int max_suspended_at_once = 0;
  int violations = 0;
  char first_violation[200] = {};
  size_t allocations_mark = 0;
  uint32_t suspended_order[1024] = {};
  int suspended_count = 0;
  int lines_when_modules_listed = -1;
  int calls_after_unsupported = 0;
  std::atomic<int> symbolize_calls{0};
  uint32_t never_suspend[8] = {};   // threads of the close: a suspend of one is a violation
  Report* report_seen = nullptr;     // the report this fake runs for: what Suspend reads of its mark
  int mark_when_suspending = -2;     // the mark of the last Suspend call, taken before the suspend: -1 means no thread is claimed as suspended yet
  uint32_t resumed_tids[64] = {};    // in order
  int resumed_count = 0;

  void Violation(const char* what) {
    if (!violations) std::snprintf(first_violation, sizeof(first_violation), "%s", what);
    ++violations;
  }
  void NotAllowedWhileSuspended(const char* name) {
    if (!suspended_tid) return;
    char text[120];
    std::snprintf(text, sizeof(text), "%s called while thread %u is suspended", name, suspended_tid);
    Violation(text);
  }

  const char* Unsupported() const override { return unsupported; }
  bool SuspendsThreads() const override { return suspends; }
  uint32_t CurrentThreadId() override {
    NotAllowedWhileSuspended("CurrentThreadId");
    if (unsupported) ++calls_after_unsupported;
    return self_tid;
  }
  int64_t NowMs() override {
    NotAllowedWhileSuspended("NowMs");
    if (virtual_clock) return clock;
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  int ListThreads(uint32_t* tids, int max, int* total) override {
    NotAllowedWhileSuspended("ListThreads");
    if (unsupported) ++calls_after_unsupported;
    *total = static_cast<int>(threads.size());
    int n = 0;
    for (const FakeThread& t : threads) {
      if (n >= max) break;
      tids[n++] = t.tid;
    }
    return n;
  }
  const FakeThread* Find(uint32_t tid) const {
    for (const FakeThread& t : threads) {
      if (t.tid == tid) return &t;
    }
    return nullptr;
  }
  void Describe(ThreadRow& row) override {
    NotAllowedWhileSuspended("Describe");
    clock += clock_step_per_describe;
    const FakeThread* t = Find(row.tid);
    if (!t) return;
    row.os = t->no_handle ? 0 : row.tid;
    std::snprintf(row.name, sizeof(row.name), "%s", t->name);
    row.cpu_user_ms = t->user_ms;
    row.cpu_kernel_ms = t->kernel_ms;
    std::snprintf(row.state, sizeof(row.state), "%s", t->state);
    std::snprintf(row.wait_channel, sizeof(row.wait_channel), "%s", t->wait_channel);
    std::snprintf(row.syscall, sizeof(row.syscall), "%s", t->syscall);
  }
  void ListModules(Report& report) override;

  bool Suspend(ThreadRow& row) override {
    NotAllowedWhileSuspended("Suspend");
    ++suspend_calls;
    for (uint32_t tid : never_suspend) {
      if (tid != 0 && tid == row.tid) Violation("a thread of the close was suspended");
    }
    if (report_seen) mark_when_suspending = report_seen->suspended_row.load();
    const FakeThread* t = Find(row.tid);
    if (!t || t->suspend_fails) return false;
    row.suspended_before = t->suspended_before;
    suspended_tid = row.tid;
    ++suspends_done;
    max_suspended_at_once = 1;
    if (suspended_count < 1024) suspended_order[suspended_count++] = row.tid;
    clock += clock_step_per_suspend;
    allocations_mark = t_allocations;
    suspender = std::this_thread::get_id();
    return true;
  }
  bool Capture(ThreadRow& row) override;  // below: the planted ones live here
  void Resume(ThreadRow& row) override {
    if (suspended_tid != row.tid) {
      if (!tolerate_late_resume) Violation("Resume of a thread that is not the suspended one");
    } else if (std::this_thread::get_id() == suspender && t_allocations != allocations_mark) {  // another thread's allocations are not the report's
      Violation("an allocation between a suspend and its resume");
    }
    ++resume_calls;
    if (resumed_count < 64) resumed_tids[resumed_count++] = row.tid;
    suspended_tid = 0;
    if (const FakeThread* t = Find(row.tid); t && t->resume_throws) throw 42;
  }
  void Close(ThreadRow&) override { NotAllowedWhileSuspended("Close"); }
  bool Symbolize(uint64_t addr, bool is_return, char* text, size_t cap) override {
    ++symbolize_calls;
    {
      std::lock_guard<std::mutex> lock(symbol_mutex);
      symbol_requests.emplace_back(addr, is_return);
    }
    if (symbols_misbehave == 1) throw 42;
    if (symbols_misbehave == 2) {
      volatile int* nowhere = reinterpret_cast<volatile int*>(8);
      *nowhere = 1;
    }
    if (symbols_block_forever) {
      std::mutex never;
      std::condition_variable cv;
      std::unique_lock<std::mutex> lock(never);
      cv.wait(lock, [] { return false; });
    }
    if (symbol_delay_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(symbol_delay_ms));
    if (!symbols_resolve) return false;
    std::snprintf(text, cap, "fn_%llx+0x4", static_cast<unsigned long long>(addr & 0xffff));
    return true;
  }
};

class CollectSink final : public Sink {
 public:
  FakeOps* ops = nullptr;
  std::vector<std::string> lines;
  void Line(const char* text) override {
    if (ops) ops->NotAllowedWhileSuspended("Sink::Line");
    lines.emplace_back(text);
  }
  std::string All() const {
    std::string all;
    for (const std::string& line : lines) all += line + "\n";
    return all;
  }
  const std::string* Find(const char* part) const {
    for (const std::string& line : lines) {
      if (Has(line, part)) return &line;
    }
    return nullptr;
  }
};

void FakeOps::ListModules(Report& report) {
  NotAllowedWhileSuspended("ListModules");
  if (sink) lines_when_modules_listed = static_cast<int>(sink->lines.size());
  report.modules_used = 0;
  for (const ModuleRow& m : modules) report.modules[report.modules_used++] = m;
}

bool FakeOps::Capture(ThreadRow& row) {
  // The planted ones: each does what the report must never do between a suspend and its resume.
  switch (plant) {
    case Plant::kAllocate: {
      g_planted_allocation = new int(7);  // a volatile store: the compiler may not drop the new and the delete as a pair
      delete g_planted_allocation;
      break;
    }
    case Plant::kLogLine:
      if (sink) sink->Line("a log line while a thread is suspended");
      break;
    case Plant::kOtherCall: {
      uint32_t ignore[4];
      int total = 0;
      ListThreads(ignore, 4, &total);
      break;
    }
    case Plant::kThrowAfterWork:
    case Plant::kNone:
      break;
  }
  const FakeThread* t = Find(row.tid);
  if (!t || t->context_fails) return false;
  if (t->throws || plant == Plant::kThrowAfterWork) throw 42;
  if (t->faults) {
    volatile int* nowhere = reinterpret_cast<volatile int*>(8);
    *nowhere = 1;  // an access violation (only reached where the build contains faults; the test is skipped elsewhere)
  }
  if (t->stalls) {
    stall_entered.store(true);
    std::unique_lock<std::mutex> lock(stall_mutex);
    stall_cv.wait(lock, [this] { return stall_release; });
  }
  row.depth = static_cast<uint8_t>(t->depth);
  const int n = t->depth < kMaxFrames ? t->depth : kMaxFrames;  // a fake that claims more than fits writes what fits
  for (int i = 0; i < n; ++i) row.frames[i] = t->frames[i];
  return true;
}

FakeThread Thread(uint32_t tid, const char* name, int depth = 0, uint64_t first_frame = 0) {
  FakeThread t;
  t.tid = tid;
  t.name = name;
  t.user_ms = 100 + tid;
  t.kernel_ms = 5;
  t.depth = depth;
  for (int i = 0; i < depth && i < 40; ++i) t.frames[i] = first_frame + static_cast<uint64_t>(i) * 0x10;
  return t;
}

ModuleRow Module(const char* name, uint64_t base, uint64_t size) {
  ModuleRow m;
  m.base = base;
  m.size = size;
  std::snprintf(m.name, sizeof(m.name), "%s", name);
  return m;
}

// The report's memory is never freed (a stuck symbol worker may still write to it), here too.
Report* NewReport() { return new Report(); }
FakeOps* NewOps() {
  auto* ops = new FakeOps();
  ops->modules.push_back(Module("game.exe", 0x140000000ull, 0x2000000));
  ops->modules.push_back(Module("sdk.dll", 0x180000000ull, 0x100000));
  ops->modules.push_back(Module("ntdll.dll", 0x7ff800000000ull, 0x200000));
  return ops;
}

Options TestOptions() {
  Options o;
  o.budget_ms = 1500;
  o.capture_ms = 500;
  return o;
}

// ---- the report on fake threads ----

void TestTheLines() {
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  ops->sink = &sink;
  ops->symbols_resolve = false;
  // Threads out of order, with the main thread in the middle; frames in two modules and one that is in none.
  FakeThread a = Thread(300, "worker-a", 3, 0x180000040ull);
  FakeThread m = Thread(120, "main", 4, 0x140000100ull);
  m.frames[3] = 0xdeadbeefull;
  FakeThread b = Thread(50, "", 0);
  ops->threads = {a, m, b};
  Options options = TestOptions();
  options.main_tid = 120;
  Report* report = NewReport();
  Run(*ops, *report, options, sink);

  Check(report->rows_used == 3 && report->threads_seen == 3, "all three threads are listed");
  Check(report->rows[0].tid == 120 && report->rows[0].main, "the main thread is first");
  Check(report->rows[1].tid == 50 && report->rows[2].tid == 300, "the others follow by id");
  Check(ops->violations == 0, std::string("no rule broken on a plain run: ") + ops->first_violation);
  Check(ops->suspends_done == 3 && ops->resume_calls == 3, "every suspended thread was resumed");
  Check(ops->suspended_order[0] == 120, "the main thread is suspended first");

  const std::string* main_line = sink.Find("thread 120 'main'");
  Check(main_line != nullptr, "the main thread has a line");
  if (main_line) {
    Check(Has(*main_line, "[MAIN, runs the close]"), "the main thread is marked");
    Check(Has(*main_line, "cpu 225 ms (user 220, kernel 5)"), "CPU time: total, user and kernel");
    Check(Has(*main_line, "game.exe+0x100 <- game.exe+0x110 <- game.exe+0x120 <- 0xdeadbeef"), "frames are module+offset, an unknown address stays raw");
  }
  const std::string* a_line = sink.Find("thread 300 'worker-a'");
  Check(a_line && Has(*a_line, "sdk.dll+0x40 <- sdk.dll+0x50 <- sdk.dll+0x60") && !Has(*a_line, "[MAIN"), "another thread: its module, not marked");
  const std::string* b_line = sink.Find("thread 50 '?'");
  Check(b_line && Has(*b_line, ": no frames"), "a thread with no name and no frames says so");
  Check(sink.Find("3 thread(s) in the process, the main thread (it runs the close) is 120, budget 1500 ms") != nullptr, "the header line");
  Check(sink.Find("stacks: 3 captured, 0 not suspended") != nullptr, "the summary line counts");
  Check(ops->lines_when_modules_listed == 1, "the header line is logged before the modules and the capture (what the log keeps if either stalls)");
}

void TestTheCapsAndTheOrder() {
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  for (uint32_t i = 0; i < 300; ++i) ops->threads.push_back(Thread(1000 + (299 - i), "t"));  // 300 threads, descending
  Options options = TestOptions();
  options.main_tid = 1150;
  options.capture_ms = 100000;
  Report* report = NewReport();
  Run(*ops, *report, options, sink);
  Check(report->rows_used == kMaxThreads, "the list is cut at the cap");
  Check(report->threads_seen == 300, "the real count is kept");
  Check(sink.Find("300 thread(s) in the process, 256 listed (the list is cut at 256)") != nullptr, "the header says the list is cut");
  Check(ops->violations == 0 && ops->suspends_done == 256 && ops->resume_calls == 256, "the cap leaves the rules unbroken: 256 suspended, 256 resumed");
  // The thread list cut at 256 held the first 256 of the 300 the fake gave, which are the highest ids: 1299 down to 1044. The main thread 1150 is among them.
  Check(report->rows[0].tid == 1150, "the main thread is first of the 256");
  bool ascending = true;
  for (int i = 2; i < report->rows_used; ++i) ascending = ascending && report->rows[i - 1].tid < report->rows[i].tid;
  Check(ascending, "after the main thread the rows are by id");

  // Frames: 40 claimed, 16 kept, and the formatter does not run past them.
  FakeOps* deep_ops = NewOps();
  CollectSink deep_sink;
  deep_sink.ops = deep_ops;
  deep_ops->threads = {Thread(7, "deep", 40, 0x140000000ull)};
  Report* deep = NewReport();
  Run(*deep_ops, *deep, TestOptions(), deep_sink);
  const std::string* deep_line = deep_sink.Find("thread 7 'deep'");
  size_t arrows = 0;
  if (deep_line) {
    for (size_t at = deep_line->find(" <- "); at != std::string::npos; at = deep_line->find(" <- ", at + 1)) ++arrows;
  }
  Check(deep_line && arrows == static_cast<size_t>(kMaxFrames) - 1, "at most 16 frames are written");

  // The line builder does not run past a small buffer.
  char tiny[24];
  ThreadRow row;
  row.tid = 5;
  std::snprintf(row.name, sizeof(row.name), "%s", "a-name-that-does-not-fit");
  row.outcome = Outcome::kCaptured;
  row.depth = 2;
  Report* none = NewReport();
  const size_t written = FormatThread(*none, row, tiny, sizeof(tiny));
  Check(written < sizeof(tiny) && std::strlen(tiny) == written, "a line into a small buffer is cut and ends with a zero");
}

void TestSkippedThreadsAndFailures() {
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  ops->self_tid = 9000;
  FakeThread self = Thread(9000, "report");
  FakeThread watcher = Thread(9001, "watcher");
  FakeThread no_open = Thread(9002, "unopened");
  no_open.no_handle = true;
  FakeThread no_suspend = Thread(9003, "nosuspend");
  no_suspend.suspend_fails = true;
  FakeThread no_context = Thread(9004, "nocontext", 2, 0x140000000ull);
  no_context.context_fails = true;
  FakeThread throws = Thread(9005, "throws", 2, 0x140000000ull);
  throws.throws = true;
  FakeThread fine = Thread(9006, "fine", 2, 0x140000000ull);
  ops->threads = {self, watcher, no_open, no_suspend, no_context, throws, fine};
  Options options = TestOptions();
  options.watcher_tid = 9001;
  Report* report = NewReport();
  Run(*ops, *report, options, sink);
  Check(ops->violations == 0, std::string("failures leave the rules unbroken: ") + ops->first_violation);
  Check(ops->suspend_calls == 4, "only the four threads that can be suspended were tried (not self, not the watcher, not the one that did not open)");
  Check(ops->suspends_done == 3 && ops->resume_calls == 3, "every thread that was suspended was resumed: the failed suspend had nothing to resume, the failed read and the throw were resumed");
  Check(sink.Find("thread 9000") && Has(*sink.Find("thread 9000"), "the report's own thread"), "self is named as the report's");
  Check(sink.Find("thread 9001") && Has(*sink.Find("thread 9001"), "the close watchdog's watcher thread"), "the watcher is named");
  Check(sink.Find("thread 9002") && Has(*sink.Find("thread 9002"), "could not be opened"), "an unopened thread says so");
  Check(sink.Find("thread 9003") && Has(*sink.Find("thread 9003"), "could not be suspended"), "a thread that could not be suspended says so");
  Check(sink.Find("thread 9004") && Has(*sink.Find("thread 9004"), "registers could not be read"), "a thread whose registers failed says so");
  Check(sink.Find("thread 9005") && Has(*sink.Find("thread 9005"), "registers could not be read"), "a capture that threw is a failed read, the thread is resumed");
  Check(sink.Find("stacks: 1 captured, 2 not suspended") != nullptr, "the summary counts");
}

void TestTheBudget() {
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  ops->clock_step_per_suspend = 100;  // each capture "takes" 100 ms
  for (uint32_t i = 0; i < 10; ++i) ops->threads.push_back(Thread(100 + i, "t", 1, 0x140000000ull));
  Options options = TestOptions();
  options.capture_ms = 250;
  options.budget_ms = 250;
  options.main_tid = 109;
  Report* report = NewReport();
  Run(*ops, *report, options, sink);
  Check(ops->suspend_calls == 3, "after 250 ms of capture no new thread is started (three took 300 ms)");
  Check(ops->suspended_order[0] == 109, "the main thread is the first to be captured, so a budget never leaves it out");
  int late = 0;
  for (int i = 0; i < report->rows_used; ++i) late += report->rows[i].outcome == Outcome::kNoTime ? 1 : 0;
  Check(late == 7, "the seven that were not reached are marked");
  Check(sink.Find("the capture budget ended before this thread") != nullptr, "the line says why");
  Check(sink.Find("7 not reached") != nullptr, "the summary counts them");
  Check(sink.Find("symbols: no time left in the budget") != nullptr, "no symbols when the budget is spent (the clock is past it)");
  Check(ops->symbolize_calls == 0, "and no symbol lookup is started");
}

void TestThePlantedViolationsAreCaught() {
  const struct {
    Plant plant;
    const char* what;
    const char* expected;
  } cases[] = {
      {Plant::kAllocate, "an allocation between a suspend and its resume", "allocation"},
      {Plant::kLogLine, "a log line between a suspend and its resume", "Sink::Line"},
      {Plant::kOtherCall, "another call between a suspend and its resume", "ListThreads called while thread"},
  };
  for (const auto& c : cases) {
    FakeOps* ops = NewOps();
    CollectSink sink;
    sink.ops = ops;
    ops->sink = &sink;
    ops->plant = c.plant;
    ops->threads = {Thread(1, "a", 1, 0x140000000ull), Thread(2, "b", 1, 0x140000000ull)};
    Report* report = NewReport();
    Run(*ops, *report, TestOptions(), sink);
    Check(ops->violations > 0, std::string("the check fails on ") + c.what);
    Check(Has(ops->first_violation, c.expected), std::string("and names it: ") + c.what + " -> " + ops->first_violation);
  }
  // A resume that does not come: the fake, which plays a core that forgot it, never gets Resume called for a thread: the end-of-run count differs.
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  ops->threads = {Thread(1, "a", 1, 0x140000000ull)};
  Report* report = NewReport();
  Run(*ops, *report, TestOptions(), sink);
  Check(ops->suspends_done == ops->resume_calls && ops->suspended_tid == 0, "an honest run ends with every suspend matched and nothing left suspended");
  // The fake as a harness: a Resume that is skipped leaves suspended_tid set and a second Suspend is refused with a violation.
  FakeOps* skip = NewOps();
  ThreadRow r1, r2;
  r1.tid = 1;
  r2.tid = 2;
  skip->threads = {Thread(1, "a"), Thread(2, "b")};
  skip->Suspend(r1);
  skip->Suspend(r2);  // r1 was never resumed
  Check(skip->violations > 0 && skip->suspended_tid != 0, "a missed resume shows as a second suspend while one is held, and a thread still suspended at the end");
}

// A fault inside the capture (Windows: an access violation in an unwind through a bad frame) ends that capture, not the process: the thread is resumed, the others
// are read, and the row says the registers could not be read.
void TestAFaultInTheCapture() {
  if (!larecomp::guarded::kContainsFaults) {
    std::printf("SKIPPED TestAFaultInTheCapture: this build has no structured exceptions to contain a fault with\n");
    return;
  }
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  FakeThread first = Thread(1, "first", 2, 0x140000000ull);
  FakeThread bad = Thread(2, "bad", 2, 0x140000000ull);
  bad.faults = true;
  FakeThread last = Thread(3, "last", 2, 0x140000000ull);
  ops->threads = {first, bad, last};
  Options options = TestOptions();
  options.main_tid = 1;
  Report* report = NewReport();
  Run(*ops, *report, options, sink);
  Check(ops->violations == 0, std::string("a fault in the capture leaves the rules unbroken: ") + ops->first_violation);
  Check(ops->suspends_done == 3 && ops->resume_calls == 3 && ops->suspended_tid == 0, "every thread was resumed, the one that faulted too");
  Check(report->suspended_row.load() == -1, "and the report does not think one is still suspended");
  Check(sink.Find("thread 2") && Has(*sink.Find("thread 2"), "registers could not be read"), "the thread whose capture faulted says so");
  Check(sink.Find("thread 3") && Has(*sink.Find("thread 3"), " <- "), "the thread behind it was captured");
  Check(sink.Find("stacks: 2 captured") != nullptr, "the summary counts the two that were read");
}

// A symbol lookup that throws or faults (dbghelp on a bad module list) ends the lookups, not the process: the raw lines are already written, and the report says
// that nothing was resolved.
void TestAFailureInTheSymbolWorker() {
  for (int kind = 1; kind <= 2; ++kind) {
    if (kind == 2 && !larecomp::guarded::kContainsFaults) {
      std::printf("SKIPPED TestAFailureInTheSymbolWorker (fault): this build has no structured exceptions to contain a fault with\n");
      continue;
    }
    const std::string what = kind == 1 ? "a lookup that throws" : "a lookup that faults";
    FakeOps* ops = NewOps();
    CollectSink sink;
    sink.ops = ops;
    ops->virtual_clock = false;
    ops->symbols_misbehave = kind;
    ops->threads = {Thread(1, "main", 3, 0x140000100ull)};
    Options options = TestOptions();
    options.budget_ms = 2000;
    options.main_tid = 1;
    Report* report = NewReport();
    const auto began = std::chrono::steady_clock::now();
    Run(*ops, *report, options, sink);
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    Check(sink.Find("thread 1 'main' [MAIN") != nullptr, "the raw lines were written before the lookups (" + what + ")");
    Check(sink.Find("symbols: 0 of 3 address(es) resolved") != nullptr, "the report says nothing was resolved (" + what + ")");
    Check(took < 1500, "and it did not wait for the budget (" + what + "): " + std::to_string(took) + " ms");
  }
}

// A capture that never returns (a GetThreadContext that waits): the thread stays suspended until another thread, the close watchdog's helper, calls ResumeSuspended.
void TestAStalledCaptureIsLetGo() {
  FakeOps* ops = NewOps();
  CollectSink* sink = new CollectSink();
  sink->ops = ops;
  FakeThread main_thread = Thread(7, "main", 2, 0x140000000ull);
  main_thread.stalls = true;
  ops->threads = {main_thread, Thread(8, "other", 2, 0x140000000ull)};
  Options options = TestOptions();
  options.main_tid = 7;
  Report* report = NewReport();
  std::thread reporter([ops, report, options, sink] { Run(*ops, *report, options, *sink); });
  while (!ops->stall_entered.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  Check(ops->suspended_tid == 7 && report->suspended_row.load() == 0, "the report is inside the capture of the main thread, which is suspended");
  const RescueResult let_go = ResumeSuspended(*ops, *report);
  Check(let_go.what == Rescue::kResumed && let_go.tid == 7 && let_go.suspended_before == 0, "ResumeSuspended says it let thread 7 go");
  Check(ops->resume_calls == 1 && ops->suspended_tid == 0, "ResumeSuspended let the suspended thread go");
  Check(report->suspended_row.load() == -1, "and the report's mark is clear");
  Check(ResumeSuspended(*ops, *report).what == Rescue::kNothingSuspended && ops->resume_calls == 1, "a second call has nothing left to let go");
  {
    std::lock_guard<std::mutex> lock(ops->stall_mutex);
    ops->stall_release = true;
  }
  ops->stall_cv.notify_all();
  reporter.join();
  Check(ops->violations == 0, std::string("no rule broken on the way: ") + ops->first_violation);
  Check(ops->suspended_tid == 0 && ops->suspends_done == 2, "the report went on to the next thread and nothing is left suspended");
  Check(ops->resume_calls == 2 && ops->resumed_count == 2 && ops->resumed_tids[0] == 7 && ops->resumed_tids[1] == 8,
        "thread 7 was resumed once, by the rescue, and not again by the report when its capture came back; thread 8 once, by the report");
}

// With nothing suspended, ResumeSuspended does nothing.
void TestNothingToLetGo() {
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  ops->threads = {Thread(1, "a", 1, 0x140000000ull)};
  Report* report = NewReport();
  Run(*ops, *report, TestOptions(), sink);
  const int resumes = ops->resume_calls;
  Check(ResumeSuspended(*ops, *report).what == Rescue::kNothingSuspended, "after a finished report ResumeSuspended says there was nothing");
  Check(ops->resume_calls == resumes, "after a finished report ResumeSuspended resumes nothing");
}

// The threads of the close itself (the watchdog's helper that waits for the report and runs the hooks, the rescue's thread that starts later) are listed and never suspended: a
// thread that is stopped while it holds a lock would stop the close, not only the report. A control run with no helper given suspends it, so the check has teeth.
bool IsTheLateCloseThread(uint32_t tid) { return tid == 9011; }
void TestTheCloseThreadsAreLeftRunning() {
  for (int given = 0; given < 2; ++given) {
    FakeOps* ops = NewOps();
    CollectSink sink;
    sink.ops = ops;
    ops->self_tid = 9000;
    ops->never_suspend[0] = given ? 9010 : 0;
    ops->never_suspend[1] = given ? 9011 : 0;
    ops->threads = {Thread(9000, "report"), Thread(9001, "watcher"), Thread(9010, "helper", 2, 0x140000000ull), Thread(9011, "rescue", 2, 0x140000000ull),
                    Thread(9012, "other", 2, 0x140000000ull)};
    Options options = TestOptions();
    options.watcher_tid = 9001;
    if (given) {
      options.helper_tid = 9010;
      options.is_close_thread = &IsTheLateCloseThread;
    }
    Report* report = NewReport();
    Run(*ops, *report, options, sink);
    if (given) {
      Check(ops->violations == 0, std::string("neither the helper nor the rescue's thread was suspended: ") + ops->first_violation);
      Check(ops->suspend_calls == 1 && ops->suspended_order[0] == 9012, "only the thread that is not the close's was suspended");
      Check(sink.Find("thread 9010") && Has(*sink.Find("thread 9010"), "thread of the close watchdog itself") && !Has(*sink.Find("thread 9010"), " <- "), "the helper is listed, and says it was left running");
      Check(sink.Find("thread 9011") && Has(*sink.Find("thread 9011"), "thread of the close watchdog itself"), "the rescue's thread too (it is asked before each suspend: it may be newer than the list)");
      Check(sink.Find("stacks: 1 captured, 4 not suspended") != nullptr, "the summary counts the four that were not");
    } else {
      Check(ops->suspend_calls == 3 && sink.Find("stacks: 3 captured") != nullptr, "control: with no close thread given the report suspends them (so the rule above is what holds them back)");
    }
  }
}

// The rescue lets go of what the report suspended, and only that: the mark is set once the suspend has worked (not before: a failed suspend, or one not yet made, leaves
// nothing for it to resume), the thread is resumed once by whoever takes the mark, and a thread that was already suspended by something else (a profiler, a debugger) is
// brought back to what it was, not released.
void TestTheRescueResumesOnlyWhatTheReportSuspended() {
  // a suspend that fails: the mark was clear while it was tried, and stays clear
  {
    FakeOps* ops = NewOps();
    CollectSink sink;
    sink.ops = ops;
    FakeThread no_suspend = Thread(5, "nosuspend", 2, 0x140000000ull);
    no_suspend.suspend_fails = true;
    ops->threads = {no_suspend};
    Report* report = NewReport();
    ops->report_seen = report;
    Run(*ops, *report, TestOptions(), sink);
    Check(ops->mark_when_suspending == -1 && report->suspended_row.load() == -1, "a suspend that failed never published a mark");
    Check(ResumeSuspended(*ops, *report).what == Rescue::kNothingSuspended && ops->resume_calls == 0, "so the rescue has nothing to resume for it");
  }
  // a thread that was suspended already (count 1): the rescue undoes the report's one suspend and says the thread had another; the report does not resume it again
  {
    FakeOps* ops = NewOps();
    CollectSink* sink = new CollectSink();
    sink->ops = ops;
    FakeThread held = Thread(7, "held", 2, 0x140000000ull);
    held.stalls = true;
    held.suspended_before = 1;
    ops->threads = {held};
    Options options = TestOptions();
    options.main_tid = 7;
    Report* report = NewReport();
    ops->report_seen = report;
    std::thread reporter([ops, report, options, sink] { Run(*ops, *report, options, *sink); });
    while (!ops->stall_entered.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    Check(ops->mark_when_suspending == -1 && report->suspended_row.load() == 0, "the mark was clear while the suspend was made and is set once it has worked");
    const RescueResult result = ResumeSuspended(*ops, *report);
    Check(result.what == Rescue::kResumed && result.tid == 7 && result.suspended_before == 1, "the rescue resumed it and knows it had been suspended before");
    {
      std::lock_guard<std::mutex> lock(ops->stall_mutex);
      ops->stall_release = true;
    }
    ops->stall_cv.notify_all();
    reporter.join();
    Check(ops->violations == 0 && ops->resume_calls == 1, std::string("one suspend, one resume: the report did not resume it again after the rescue: ") + ops->first_violation);
    const std::string* line = sink->Find("thread 7");
    Check(line && Has(*line, "already suspended 1 time(s) when the report stopped it"), "the report's line says the thread had been suspended already");
  }
  // a resume that throws, in the rescue and in the report's own path: said, not swallowed, and the process goes on
  {
    FakeOps* ops = NewOps();
    CollectSink* sink = new CollectSink();
    sink->ops = ops;
    FakeThread held = Thread(7, "held", 2, 0x140000000ull);
    held.stalls = true;
    held.resume_throws = true;
    ops->threads = {held};
    Report* report = NewReport();
    std::thread reporter([ops, report, sink] { Run(*ops, *report, TestOptions(), *sink); });
    while (!ops->stall_entered.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    const RescueResult result = ResumeSuspended(*ops, *report);
    Check(result.what == Rescue::kResumeFailed && result.tid == 7, "a rescue whose resume throws says so");
    {
      std::lock_guard<std::mutex> lock(ops->stall_mutex);
      ops->stall_release = true;
    }
    ops->stall_cv.notify_all();
    reporter.join();
  }
  {
    FakeOps* ops = NewOps();
    CollectSink sink;
    sink.ops = ops;
    FakeThread thrower = Thread(7, "thrower", 2, 0x140000000ull);
    thrower.resume_throws = true;
    ops->threads = {thrower, Thread(8, "after", 2, 0x140000000ull)};
    Report* report = NewReport();
    Run(*ops, *report, TestOptions(), sink);
    Check(sink.Find("thread 7") && Has(*sink.Find("thread 7"), "RESUME FAILED"), "a resume of the report's own that throws is written on the thread's line");
    Check(sink.Find("thread 8") && Has(*sink.Find("thread 8"), " <- ") && sink.Find("1 thread(s) could not be resumed by the report") != nullptr, "the report went on to the next thread, and counts the failure");
  }
}

// The entry points the close watchdog uses (RunInThisProcess records the report, RescueSuspendedThread lets go of its thread), on a fake operating system: a rescue that does
// nothing, or one that does not know the report, leaves the thread suspended and fails here.
void TestTheRescueEntryPoint() {
  FakeOps* ops = NewOps();
  CollectSink* sink = new CollectSink();
  sink->ops = ops;
  FakeThread main_thread = Thread(7, "main", 2, 0x140000000ull);
  main_thread.stalls = true;
  ops->threads = {main_thread, Thread(8, "other", 2, 0x140000000ull)};
  Options options = TestOptions();
  options.main_tid = 7;
  std::thread reporter([ops, sink, options] { RunInThisProcess(options, *sink, ops); });
  while (!ops->stall_entered.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  Check(ops->suspended_tid == 7, "the report is inside the capture of thread 7, which is suspended");
  const RescueResult result = RescueSuspendedThread();
  Check(result.what == Rescue::kResumed && result.tid == 7, "RescueSuspendedThread found the report and let thread 7 go");
  Check(ops->suspended_tid == 0 && ops->resume_calls == 1, "thread 7 is running again");
  {
    std::lock_guard<std::mutex> lock(ops->stall_mutex);
    ops->stall_release = true;
  }
  ops->stall_cv.notify_all();
  reporter.join();
  Check(ops->violations == 0 && ops->resume_calls == 2, std::string("the report finished, resuming only thread 8 itself: ") + ops->first_violation);
  Check(RescueSuspendedThread().what == Rescue::kNothingSuspended, "and afterwards there is nothing to let go");
}

// A return address points at the instruction after the call, which may belong to the next function: the lookup is one byte earlier, for every frame but the first.
void TestReturnAddressesAreLookedUpEarlier() {
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  ops->virtual_clock = false;
  FakeThread main_thread = Thread(1, "main", 3);
  main_thread.frames[0] = 0x140000200ull;
  main_thread.frames[1] = 0x140000100ull;  // a return address here ...
  main_thread.frames[2] = 0x140000300ull;
  FakeThread other = Thread(2, "other", 2);
  other.frames[0] = 0x140000100ull;  // ... and the first frame of another thread: the plain address wins
  other.frames[1] = 0x140000400ull;
  ops->threads = {main_thread, other};
  Options options = TestOptions();
  options.main_tid = 1;
  options.budget_ms = 2000;
  Report* report = NewReport();
  Run(*ops, *report, options, sink);
  bool first_is_plain = false, shared_is_plain = false, return_is_marked = false, others_marked = true;
  {
    std::lock_guard<std::mutex> lock(ops->symbol_mutex);
    for (const auto& request : ops->symbol_requests) {
      if (request.first == 0x140000200ull) first_is_plain = !request.second;
      if (request.first == 0x140000100ull) shared_is_plain = !request.second;
      if (request.first == 0x140000300ull) return_is_marked = request.second;
      if (request.first == 0x140000400ull) others_marked = others_marked && request.second;
    }
    Check(ops->symbol_requests.size() == 4, "four distinct addresses were asked for");
  }
  Check(first_is_plain, "the first frame of a thread is looked up at its own address");
  Check(shared_is_plain, "an address that is the first frame of one thread and a return address of another stays plain");
  Check(return_is_marked && others_marked, "the other frames are looked up as return addresses");
}

// The capture budget starts at the first suspend, so a long step 1 (a slow thread list) does not leave the main thread out.
void TestTheCaptureBudgetStartsAtTheFirstSuspend() {
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  ops->clock_step_per_describe = 900;  // ten threads: nine seconds before the first suspend
  ops->clock_step_per_suspend = 100;
  for (uint32_t i = 0; i < 10; ++i) ops->threads.push_back(Thread(100 + i, "t", 1, 0x140000000ull));
  Options options = TestOptions();
  options.capture_ms = 250;
  options.budget_ms = 1000000;
  options.main_tid = 109;
  Report* report = NewReport();
  Run(*ops, *report, options, sink);
  Check(ops->suspend_calls == 3, "three threads fit in the 250 ms of capture, however long step 1 took: " + std::to_string(ops->suspend_calls));
  Check(ops->suspended_order[0] == 109, "and the first is the main thread");
}

void TestOneThreadAtATime() {
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  for (uint32_t i = 0; i < 40; ++i) ops->threads.push_back(Thread(500 + i, "t", 2, 0x140000000ull));
  Report* report = NewReport();
  Run(*ops, *report, TestOptions(), sink);
  Check(ops->violations == 0 && ops->max_suspended_at_once == 1 && ops->suspends_done == 40 && ops->resume_calls == 40, "40 threads, one at a time, each resumed");
  Check(ops->suspended_tid == 0, "nothing is left suspended");
}

void TestSymbols() {
  // They are looked up on a thread of their own and logged after the raw lines.
  FakeOps* ops = NewOps();
  CollectSink sink;
  sink.ops = ops;
  ops->virtual_clock = false;
  ops->threads = {Thread(1, "main", 3, 0x140000100ull), Thread(2, "other", 3, 0x140000100ull)};
  Options options = TestOptions();
  options.main_tid = 1;
  options.budget_ms = 2000;
  Report* report = NewReport();
  Run(*ops, *report, options, sink);
  Check(ops->symbolize_calls == 3, "an address that two threads share is looked up once");
  const std::string* symbols = sink.Find("thread 1 'main' symbols:");
  Check(symbols && Has(*symbols, "game.exe!fn_100+0x4 <- game.exe!fn_110+0x4 <- game.exe!fn_120+0x4"), "the symbol line has module!name for each frame");
  Check(sink.Find("symbols: 3 of 3 address(es) resolved") != nullptr, "the summary counts them");
  size_t raw = 0, sym = 0;
  for (size_t i = 0; i < sink.lines.size(); ++i) {
    if (Has(sink.lines[i], "' symbols:")) sym = i;
    if (Has(sink.lines[i], "thread 2 'other' cpu")) raw = i;
  }
  Check(raw < sym, "the raw lines come before the symbols");

  // A lookup that never returns (the symbol lock is held by the stuck thread): the report ends inside its budget with what it has.
  FakeOps* stuck = NewOps();
  CollectSink stuck_sink;
  stuck_sink.ops = stuck;
  stuck->virtual_clock = false;
  stuck->symbols_block_forever = true;
  stuck->threads = {Thread(1, "main", 3, 0x140000100ull)};
  Options stuck_options = TestOptions();
  stuck_options.budget_ms = 300;
  stuck_options.main_tid = 1;
  Report* stuck_report = NewReport();
  const auto began = std::chrono::steady_clock::now();
  Run(*stuck, *stuck_report, stuck_options, stuck_sink);
  const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
  Check(took >= 250 && took < 1500, "a symbol lookup that never returns costs the budget and no more: " + std::to_string(took) + " ms");
  Check(stuck_sink.Find("symbols: 0 of 3 address(es) resolved within the budget; 3 were not ready") != nullptr, "and the report says what was not ready");
  Check(stuck_sink.Find("thread 1 'main' [MAIN") != nullptr, "the raw lines were written before the wait");

  // Lookups that are slow but finish: the ones done in time are logged, the rest are not.
  FakeOps* slow = NewOps();
  CollectSink slow_sink;
  slow_sink.ops = slow;
  slow->virtual_clock = false;
  slow->symbol_delay_ms = 120;
  slow->threads = {Thread(1, "main", 6, 0x140000100ull)};
  Options slow_options = TestOptions();
  slow_options.budget_ms = 350;
  slow_options.main_tid = 1;
  Report* slow_report = NewReport();
  Run(*slow, *slow_report, slow_options, slow_sink);
  int done = 0;
  for (int s = 0; s < slow_report->symbols_used; ++s) done += slow_report->symbols[s].done.load() == 1 ? 1 : 0;
  Check(done >= 1 && done < 6, "a slow lookup gets what the budget allows (" + std::to_string(done) + " of 6)");
  Check(slow_sink.Find("were not ready") != nullptr, "and the line says the rest were not ready");
}

void TestOtherPlatforms() {
  FakeOps* none = NewOps();
  CollectSink none_sink;
  none_sink.ops = none;
  none->unsupported = "no thread report on this platform";
  none->threads = {Thread(1, "main")};
  Report* r0 = NewReport();
  Run(*none, *r0, TestOptions(), none_sink);
  Check(none_sink.lines.size() == 1 && none_sink.lines[0] == "no thread report on this platform", "a platform with no report logs one line saying so");
  Check(none->calls_after_unsupported == 0 && none->suspend_calls == 0, "and touches no thread");

  // Linux: no suspend, name/state/wait channel/syscall read up front.
  FakeOps* lin = NewOps();
  CollectSink lin_sink;
  lin_sink.ops = lin;
  lin->suspends = false;
  FakeThread futex = Thread(42, "game-main");
  futex.state = "S";
  futex.wait_channel = "futex_wait_queue";
  futex.syscall = "202 0x7f00 0x80";
  lin->threads = {futex, Thread(43, "other")};
  Options o = TestOptions();
  o.main_tid = 42;
  Report* r1 = NewReport();
  Run(*lin, *r1, o, lin_sink);
  const std::string* line = lin_sink.Find("thread 42 'game-main'");
  Check(line && Has(*line, ", state S, wchan futex_wait_queue, syscall 202 0x7f00 0x80") && Has(*line, "[MAIN"), "Linux: state, wait channel and system call are on the line");
  Check(lin->suspend_calls == 0 && lin->resume_calls == 0, "Linux: nothing is suspended");
  Check(lin_sink.Find("0 captured") != nullptr, "Linux: no stack is claimed");
}

// ---- the real thing, on this machine's own threads ----

std::mutex g_park_mutex;
std::condition_variable g_park_cv;
bool g_park_release = false;
std::atomic<int> g_parked{0};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void ParkedHere() {
  std::unique_lock<std::mutex> lock(g_park_mutex);
  ++g_parked;
  g_park_cv.wait(lock, [] { return g_park_release; });
}

// A thread that runs (never waits) in a function that keeps its frame pointer in RBP: the dynamic allocation, whose size the compiler cannot know, makes it do that.
// Unwinding out of this frame reads RBP from the captured registers, so a capture that asked for less than the integer registers (CONTEXT_CONTROL, say) walks to a
// bad address, every time: "a thread that is running is captured too" must then fail as a check, and the fault must not end the program.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void SpinInAFrameWithAFramePointer(const std::atomic<bool>& stop) {
#if defined(_WIN32)
  volatile char* frame = static_cast<volatile char*>(_alloca(128 + static_cast<size_t>(g_parked.load()) % 7));
#else
  volatile char frame_storage[1] = {};
  volatile char* frame = frame_storage;
#endif
  volatile unsigned long long x = 0;
  while (!stop.load(std::memory_order_relaxed)) {
    x = x + 1;
    frame[0] = static_cast<char>(x);
  }
}

void NameThisThread(const wchar_t* wide_name, const char* narrow_name) {
#if defined(_WIN32)
  (void)narrow_name;
  SetThreadDescription(GetCurrentThread(), wide_name);
#elif defined(__linux__)
  (void)wide_name;
  pthread_setname_np(pthread_self(), narrow_name);
#else
  (void)wide_name;
  (void)narrow_name;
#endif
}

#if defined(_WIN32)
// Every thread of this process but the caller: suspend and resume it once, and the count it had before says whether the report left it suspended.
int ThreadsLeftSuspended() {
  int left = 0;
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return -1;
  THREADENTRY32 entry{};
  entry.dwSize = sizeof(entry);
  if (Thread32First(snapshot, &entry)) {
    do {
      if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == GetCurrentThreadId()) continue;
      HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID);
      if (!thread) continue;
      const DWORD before = SuspendThread(thread);
      if (before != 0 && before != static_cast<DWORD>(-1)) ++left;
      ResumeThread(thread);
      CloseHandle(thread);
    } while (Thread32Next(snapshot, &entry));
  }
  CloseHandle(snapshot);
  return left;
}
#endif

bool g_print = false;  // --print: show the real report

void TestTheRealThreads() {
  std::atomic<uint32_t> parked_tid{0};
  std::thread parked([&parked_tid] {
    NameThisThread(L"hangtest-parked", "hangtest-parked");
    parked_tid.store(CurrentThreadId());
    ParkedHere();
  });
  std::atomic<bool> stop_spin{false};
  std::thread spinner([&stop_spin] {
    NameThisThread(L"hangtest-spin", "hangtest-spin");
    SpinInAFrameWithAFramePointer(stop_spin);
  });
  while (g_parked.load() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));  // the names are set before the park, the spin starts a moment later

  // This thread plays the report's own (the helper of EndAfterHang); the parked one plays the main thread that is stuck.
  class Lines final : public Sink {
   public:
    std::vector<std::string> lines;
    void Line(const char* text) override { lines.emplace_back(text); }
  } sink;
  Options options;
  options.budget_ms = 1500;
  options.capture_ms = 1000;
  options.main_tid = parked_tid.load();
  RunInThisProcess(options, sink);
  std::string all;
  for (const std::string& line : sink.lines) all += line + "\n";
  if (g_print) std::printf("%s", all.c_str());
  const std::string* parked_line = nullptr;
  const std::string* spin_line = nullptr;
  for (const std::string& line : sink.lines) {
    if (Has(line, "'hangtest-parked'")) parked_line = &line;
    if (Has(line, "'hangtest-spin'")) spin_line = &line;
  }

#if defined(_WIN32)
  char exe_path[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, exe_path, MAX_PATH);
  const char* slash = std::strrchr(exe_path, '\\');
  const std::string exe_name = slash ? slash + 1 : exe_path;
  Check(parked_line != nullptr, "the parked thread has a line, with its name");
  if (parked_line) {
    Check(Has(*parked_line, "[MAIN, runs the close]"), "and is marked as the main thread");
    Check(Has(*parked_line, "ntdll.dll+0x"), "and has a stack that starts in the system: " + *parked_line);
    Check(Has(*parked_line, (exe_name + "+0x").c_str()), "and the stack goes through this program (module+offset): " + *parked_line);
  }
  Check(spin_line && Has(*spin_line, (exe_name + "+0x").c_str()), "a thread that is running is captured too, in this program");
  Check(spin_line && Has(*spin_line, " <- ") && Has(*spin_line, "ntdll.dll+0x"), "and its stack goes on to the system's thread start, not just one frame: " + (spin_line ? *spin_line : std::string("(no line)")));
  Check(Has(all, "stacks: "), "the summary line is there");
  Check(ThreadsLeftSuspended() == 0, "no thread is left suspended after the report");
#elif defined(__linux__)
  Check(parked_line && Has(*parked_line, ", state S") && Has(*parked_line, "[MAIN"), "Linux: the parked thread is asleep and marked");
  Check(spin_line != nullptr, "Linux: the spinning thread is listed");
#else
  Check(sink.lines.size() == 1 && Has(all, "no thread report"), "this platform: one line, no thread report");
  (void)parked_line;
  (void)spin_line;
#endif

  {
    std::lock_guard<std::mutex> lock(g_park_mutex);
    g_park_release = true;
  }
  g_park_cv.notify_all();
  stop_spin.store(true);
  parked.join();
  spinner.join();
}

// The real operating system, with a note of every thread the report tried to suspend: what a test needs to say "this thread was never touched".
class RecordingOps final : public Ops {
 public:
  explicit RecordingOps(Ops& inner) : inner_(inner) {}
  uint32_t tried[kMaxThreads] = {};  // fixed: Suspend is called before the thread is stopped, but nothing here allocates
  int tried_count = 0;
  bool Tried(uint32_t tid) const {
    for (int i = 0; i < tried_count; ++i) {
      if (tried[i] == tid) return true;
    }
    return false;
  }
  const char* Unsupported() const override { return inner_.Unsupported(); }
  bool SuspendsThreads() const override { return inner_.SuspendsThreads(); }
  uint32_t CurrentThreadId() override { return inner_.CurrentThreadId(); }
  int64_t NowMs() override { return inner_.NowMs(); }
  int ListThreads(uint32_t* tids, int max, int* total) override { return inner_.ListThreads(tids, max, total); }
  void Describe(ThreadRow& row) override { inner_.Describe(row); }
  void ListModules(Report& report) override { inner_.ListModules(report); }
  bool Suspend(ThreadRow& row) override {
    if (tried_count < kMaxThreads) tried[tried_count++] = row.tid;
    return inner_.Suspend(row);
  }
  bool Capture(ThreadRow& row) override { return inner_.Capture(row); }
  void Resume(ThreadRow& row) override { inner_.Resume(row); }
  void Close(ThreadRow& row) override { inner_.Close(row); }
  bool Symbolize(uint64_t addr, bool is_return, char* text, size_t cap) override { return inner_.Symbolize(addr, is_return, text, cap); }

 private:
  Ops& inner_;
};

// The real report on this machine's own threads, with one of them named as the watchdog's helper: it is listed (the real thread list has it), never suspended, and its
// line says why; a thread that is not the helper is suspended (the control), and no thread is left suspended.
void TestTheRealHelperIsLeftRunning() {
  if (!PlatformOps().SuspendsThreads()) {
    std::printf("SKIPPED TestTheRealHelperIsLeftRunning: this platform has no thread suspend in the report\n");
    return;
  }
  std::atomic<uint32_t> helper_tid{0}, other_tid{0};
  std::atomic<bool> release{false};
  const auto park = [&release](std::atomic<uint32_t>& tid, const wchar_t* wide, const char* narrow) {
    NameThisThread(wide, narrow);
    tid.store(CurrentThreadId());
    while (!release.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  };
  std::thread helper([&] { park(helper_tid, L"hangtest-helper", "hangtest-helper"); });
  std::thread other([&] { park(other_tid, L"hangtest-other", "hangtest-other"); });
  while (helper_tid.load() == 0 || other_tid.load() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  for (int given = 1; given >= 0; --given) {
    RecordingOps ops(PlatformOps());
    CollectSink sink;
    Options options;
    options.budget_ms = 1500;
    options.capture_ms = 1000;
    options.helper_tid = given ? helper_tid.load() : 0;
    Report* report = NewReport();
    Run(ops, *report, options, sink);
    bool listed = false;
    for (int i = 0; i < report->rows_used; ++i) listed = listed || report->rows[i].tid == helper_tid.load();
    Check(listed, "the real thread list has the helper thread");
    Check(ops.Tried(other_tid.load()), "the other thread was suspended");
    if (given) {
      Check(!ops.Tried(helper_tid.load()), "the helper thread was never suspended");
      const std::string* line = sink.Find("'hangtest-helper'");
      Check(line && Has(*line, "thread of the close watchdog itself"), "and its line says it was left running: " + (line ? *line : std::string("(no line)")));
    } else {
      Check(ops.Tried(helper_tid.load()), "control: a thread that is not named as the helper is suspended like any other");
    }
  }
#if defined(_WIN32)
  Check(ThreadsLeftSuspended() == 0, "no thread is left suspended");
#endif
  release.store(true, std::memory_order_release);
  helper.join();
  other.join();
}

#if defined(_WIN32)
// A real thread that something else (a profiler, a debugger) has suspended already: the report stops it again, notes that it had one suspend, reads it, and takes it back to
// that one suspend (not to running: it is not the report's to let go).
void TestARealThreadThatWasSuspendedAlready() {
  std::atomic<uint32_t> tid{0};
  std::atomic<bool> release{false};
  std::thread thread([&] {
    NameThisThread(L"hangtest-held", "hangtest-held");
    tid.store(CurrentThreadId());
    while (!release.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  });
  while (tid.load() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  HANDLE handle = OpenThread(THREAD_SUSPEND_RESUME, FALSE, tid.load());
  Check(handle != nullptr && SuspendThread(handle) == 0, "the test stops the thread first (its suspend count is 1)");
  class Lines final : public Sink {
   public:
    void Line(const char*) override {}
  } sink;
  Options options;
  options.budget_ms = 1500;
  options.capture_ms = 1000;
  Report* report = NewReport();
  Run(PlatformOps(), *report, options, sink);
  const ThreadRow* row = nullptr;
  for (int i = 0; i < report->rows_used; ++i) {
    if (report->rows[i].tid == tid.load()) row = &report->rows[i];
  }
  Check(row != nullptr && row->suspended_before == 1, "the report saw that the thread already had one suspend");
  Check(row != nullptr && row->outcome == Outcome::kCaptured && row->depth > 0, "and read its stack");
  if (handle) {
    Check(ResumeThread(handle) == 1, "after the report the thread has exactly the one suspend it had (the report took back only its own)");
    CloseHandle(handle);
  }
  release.store(true, std::memory_order_release);
  thread.join();
}
#endif

#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
// Code made by hand, with unwind data for two of its functions, so that the two things the stack walk of hang_report_os.cpp does for a real thread can be shown on code whose
// layout is known:
//   * a leaf (the first frame is a function with no unwind data that has not moved the stack pointer): its caller's address is the one at the top of the stack;
//   * a call that is the last instruction of its function: the return address is the first byte of the NEXT function, so the function that made the call is the one that holds the
//     address before it (Rip - 1). The next function has another frame size, so a walk that looks the address itself up unwinds the wrong amount and loses the thread's own frames.
//   offset 0x00  A:  sub rsp,0x28 ; mov rax,C ; call rax          (ends with the call: 16 bytes; unwind data: allocation of 0x28)
//   offset 0x10  B:  sub rsp,0x48 ; add rsp,0x48 ; ret            (9 bytes; unwind data: allocation of 0x48)
//   offset 0x20  C:  pause ; jmp back to the pause                (a leaf with no unwind data)
struct HandMadeCode {
  uint8_t* base = nullptr;
  RUNTIME_FUNCTION table[2] = {};
  static constexpr uint32_t kA = 0x00, kAEnd = 0x10, kB = 0x10, kBEnd = 0x19, kC = 0x20;
  bool Make() {
    base = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!base) return false;
    std::memset(base, 0xCC, 4096);
    const uint8_t a_head[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0xB8};  // sub rsp,0x28 ; mov rax, imm64
    std::memcpy(base + kA, a_head, sizeof(a_head));
    const uint64_t c_address = reinterpret_cast<uint64_t>(base + kC);
    std::memcpy(base + kA + sizeof(a_head), &c_address, 8);
    base[kA + 14] = 0xFF;  // call rax
    base[kA + 15] = 0xD0;
    const uint8_t b_code[] = {0x48, 0x83, 0xEC, 0x48, 0x48, 0x83, 0xC4, 0x48, 0xC3};
    std::memcpy(base + kB, b_code, sizeof(b_code));
    const uint8_t c_code[] = {0xF3, 0x90, 0xEB, 0xFC};  // pause ; jmp -4
    std::memcpy(base + kC, c_code, sizeof(c_code));
    // unwind data: version 1, no flags, prolog of 4 bytes, one code (offset 4, UWOP_ALLOC_SMALL, size = 8 * info + 8), no frame register
    const uint8_t unwind_a[] = {0x01, 0x04, 0x01, 0x00, 0x04, 0x42, 0x00, 0x00};  // 0x28 = 8 * 4 + 8
    const uint8_t unwind_b[] = {0x01, 0x04, 0x01, 0x00, 0x04, 0x82, 0x00, 0x00};  // 0x48 = 8 * 8 + 8
    std::memcpy(base + 0x100, unwind_a, sizeof(unwind_a));
    std::memcpy(base + 0x110, unwind_b, sizeof(unwind_b));
    table[0].BeginAddress = kA;
    table[0].EndAddress = kAEnd;
    table[0].UnwindData = 0x100;
    table[1].BeginAddress = kB;
    table[1].EndAddress = kBEnd;
    table[1].UnwindData = 0x110;
    return RtlAddFunctionTable(table, 2, reinterpret_cast<DWORD64>(base)) != FALSE;
  }
  uint64_t At(uint32_t offset) const { return reinterpret_cast<uint64_t>(base) + offset; }
  void Run() const { reinterpret_cast<void (*)()>(base + kA)(); }
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void RunTheHandMadeCode(const HandMadeCode* code) {
  code->Run();
  g_parked.fetch_add(1);  // never reached: the code spins; keeps the call from being the end of this function
}

void TestTheStackWalkOfARealThread() {
  HandMadeCode& code = *new HandMadeCode();  // never freed: the thread that spins in it is left running, and the function table it registers must stay
  if (!code.Make()) {
    std::printf("SKIPPED TestTheStackWalkOfARealThread: no executable memory or no function table\n");
    return;
  }
  std::atomic<uint32_t> tid{0};
  std::thread spinner([&] {
    NameThisThread(L"hangtest-handmade", "hangtest-handmade");
    tid.store(CurrentThreadId());
    RunTheHandMadeCode(&code);
  });
  while (tid.load() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  class Lines final : public Sink {
   public:
    void Line(const char*) override {}
  } sink;
  Options options;
  options.budget_ms = 1500;
  options.capture_ms = 1000;
  Report* report = NewReport();
  Run(PlatformOps(), *report, options, sink);
  const ThreadRow* row = nullptr;
  for (int i = 0; i < report->rows_used; ++i) {
    if (report->rows[i].tid == tid.load()) row = &report->rows[i];
  }
  Check(row != nullptr && row->outcome == Outcome::kCaptured, "the thread that spins in the hand-made code was captured");
  if (row && row->outcome == Outcome::kCaptured) {
    Check(row->depth >= 4, "the walk went through the leaf, the hand-made caller and on into this program: " + std::to_string(row->depth) + " frames");
    Check(row->depth >= 1 && row->frames[0] >= code.At(HandMadeCode::kC) && row->frames[0] < code.At(HandMadeCode::kC) + 4,
          "the first frame is in the leaf (the pause or the jump back), which has no unwind data");
    Check(row->depth >= 2 && row->frames[1] == code.At(HandMadeCode::kAEnd), "its caller's address is read from the top of the stack: the byte after the call, the first of B");
    DWORD64 base_of_thread_function = 0;
    PRUNTIME_FUNCTION thread_function = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(&RunTheHandMadeCode), &base_of_thread_function, nullptr);
    DWORD64 base_of_frame = 0;
    PRUNTIME_FUNCTION frame = row->depth >= 3 ? RtlLookupFunctionEntry(row->frames[2] - 1, &base_of_frame, nullptr) : nullptr;
    Check(thread_function && frame && frame->BeginAddress == thread_function->BeginAddress && base_of_frame == base_of_thread_function,
          "the third frame is in the function that called the hand-made code: the call that ended A was unwound with A's data, not B's");
    Check(row->depth >= 1 && row->frames[row->depth - 1] != 0, "no frame is zero");
  }
  spinner.detach();  // it never returns (the code spins), and the process ends at the end of main; the code and its function table are never freed
}

// WindowsOps::Symbolize looks a return address up one byte earlier: with symbols named for A and B (a user module made for the test), the address that is both the end of A
// and the start of B is "A+0x10" as a return address and "B+0x0" as a plain one.
void TestSymbolizeLooksReturnAddressesUpEarlier() {
  HandMadeCode& code = *new HandMadeCode();
  if (!code.Make()) {
    std::printf("SKIPPED TestSymbolizeLooksReturnAddressesUpEarlier: no executable memory\n");
    return;
  }
  const HANDLE process = GetCurrentProcess();
  SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
  const bool initialized = SymInitialize(process, nullptr, FALSE) != FALSE || GetLastError() == ERROR_INVALID_PARAMETER;  // already initialized is fine
  const DWORD64 module = initialized ? SymLoadModuleEx(process, nullptr, "handmade.dll", "handmade", reinterpret_cast<DWORD64>(code.base), 4096, nullptr, SLMFLAG_VIRTUAL) : 0;
  const bool named = module != 0 && SymAddSymbol(process, module, "HandMadeA", code.At(HandMadeCode::kA), HandMadeCode::kAEnd - HandMadeCode::kA, 0) &&
                     SymAddSymbol(process, module, "HandMadeB", code.At(HandMadeCode::kB), HandMadeCode::kBEnd - HandMadeCode::kB, 0);
  if (!named) {
    std::printf("SKIPPED TestSymbolizeLooksReturnAddressesUpEarlier: dbghelp would not take the hand-made symbols (error %lu)\n", GetLastError());
    return;
  }
  char as_return[128] = {};
  char as_plain[128] = {};
  const bool found_return = PlatformOps().Symbolize(code.At(HandMadeCode::kAEnd), true, as_return, sizeof(as_return));
  const bool found_plain = PlatformOps().Symbolize(code.At(HandMadeCode::kAEnd), false, as_plain, sizeof(as_plain));
  Check(found_return && std::strcmp(as_return, "HandMadeA+0x10") == 0, std::string("a return address names the function that made the call: ") + as_return);
  Check(found_plain && std::strcmp(as_plain, "HandMadeB+0x0") == 0, std::string("a plain address names the function it is in: ") + as_plain);
}
#endif

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) g_print = g_print || std::strcmp(argv[i], "--print") == 0;
  TestTheLines();
  TestTheCapsAndTheOrder();
  TestSkippedThreadsAndFailures();
  TestTheBudget();
  TestThePlantedViolationsAreCaught();
  TestAFaultInTheCapture();
  TestAFailureInTheSymbolWorker();
  TestAStalledCaptureIsLetGo();
  TestNothingToLetGo();
  TestTheCloseThreadsAreLeftRunning();
  TestTheRescueResumesOnlyWhatTheReportSuspended();
  TestTheRescueEntryPoint();
  TestReturnAddressesAreLookedUpEarlier();
  TestTheCaptureBudgetStartsAtTheFirstSuspend();
  TestOneThreadAtATime();
  TestSymbols();
  TestOtherPlatforms();
  TestTheRealThreads();
  TestTheRealHelperIsLeftRunning();
#if defined(_WIN32)
  TestARealThreadThatWasSuspendedAlready();
#endif
#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
  TestTheStackWalkOfARealThread();
  TestSymbolizeLooksReturnAddressesUpEarlier();
#else
  std::printf("SKIPPED TestTheStackWalkOfARealThread and TestSymbolizeLooksReturnAddressesUpEarlier: Windows x64 only\n");
#endif
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
