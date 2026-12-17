// A check that needs no game: the fast exit of exit_fast.h. Build: cmake --build <build dir> --target larecomp_exit_fast_test, then run it;
// exit 0 = passed.
//
// What it proves, each in a child process (the exit has to be real):
//   * THE RACE: a function-local static whose destructor marks its table destroyed, and a
//     straggler thread that keeps using the table, as a guest thread does while the C runtime's exit runs the exe's static destructors.
//       legacy   mcla_fast_exit off: Finish returns, main returns, the destructor runs, the straggler meets the destroyed table (status 77: the
//                control, the test sees the bug's order happen; if it does not, the test proves nothing)
//       fast     mcla_fast_exit on: Finish ends the process, no destructor runs, the straggler never meets anything (status 0)
//   * THE CODE: the exit status is the code given (42), with the process ended by Finish.
//   * THE ORDER: the flush hooks run in the order they were added, a hook that throws does not stop the next one, then the note hook (the
//     "Process exiting normally" line) runs, then the process ends.
//   * THE OFF SWITCH STILL FLUSHES: with mcla_fast_exit off Finish returns the code and main returns, but the flush hooks have run:
//     the exe's statics are immortal in both modes, so a writer that finished its file in its destructor needs its hook there too.
//   * A WRITE QUEUED JUST BEFORE THE EXIT LANDS: a writer thread that writes what it is given every 3 s (a log's flush interval) is given five
//     lines and the process exits at once. With its flush hook registered all five are in the file; without the hook none is (the control: the
//     queue is lost when the process ends without running the destructors, which is what the hooks are for).
//   * STDIO: a FILE* written with fprintf and never flushed is complete after Finish (fflush(nullptr)); after EndProcessNow alone it is not.
//   * THE WATCHDOG: The 5 s close watchdog calls EndAfterHang when shutdown stalls. Hooks that have not run execute on a helper
//     thread. The stalled hook is skipped. The "before" and "after" lines come in order, the note hook does not
//     run, and the status is kWatchdogExitCode (not 0). When the helper itself is stuck (a hook that never returns) the process still ends within the bound.
//   * THE REPORT MAY FAIL: the thread report (hang_report.h) runs as the watchdog's `before` hook. A `before` that throws, one that never returns, a report whose capture
//     faults (Windows) and one whose capture never returns with a thread suspended must each leave the flush hooks their turn, resume the thread and end with 124.
//   * THE CLOSE'S OWN THREADS: the helper's and the rescue's thread ids are published (HelperThreadId, IsCloseThread) so that the thread report leaves them running; a helper
//     that is frozen for good (suspended, as the report once could do) does not hold the process past the watcher's bound; the watcher's wait takes no lock (WaitForFlag);
//     a `before` whose thread cannot be started is skipped, never run on the helper.
//   * THE TABLE: AddFlush keeps a function once, refuses a null hook and the 33rd one, RunFlushes runs each hook once.
// The straggler's table says "destroyed" through a flag instead of reading freed memory, so the control is a clean status, not an access violation.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <latch>
#include <memory>
#include <mutex>
#include <new>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "exit_fast.h"
#include "gpu/shutdown_rules.h"
#include "guarded_call.h"
#include "hang_report.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

// Allocation that a test can make fail: the next allocation of the thread that asks (and only that one) throws std::bad_alloc. Everything else is malloc, as before.
thread_local bool t_fail_next_allocation = false;

void* operator new(std::size_t size) {
  if (t_fail_next_allocation) {
    t_fail_next_allocation = false;
    throw std::bad_alloc();
  }
  if (void* memory = std::malloc(size != 0 ? size : 1)) return memory;
  throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(cond)) {                                                           \
      ++g_failed;                                                            \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
    }                                                                        \
  } while (0)

constexpr int kMetDestroyed = 77;  // the straggler met the destroyed table
constexpr int kWatchdog = 99;      // the child ran out of time (a bug in the test, not in the code under test)

// ---- the straggler's table (larecomp::settings::State in miniature, as immortal_test.cpp has it)
struct Table {
  std::mutex mutex;
  std::unordered_map<std::string, int> flat;
  std::atomic<bool> destroyed{false};

  Table() { flat["gpu.driver"] = 1; }
  ~Table() {
    destroyed.store(true, std::memory_order_release);
    // The rest of the exe's static destruction: the main thread stays inside exit() for a while, the straggler keeps running.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  bool Find(const std::string& name) {
    std::lock_guard<std::mutex> lock(mutex);
    if (destroyed.load(std::memory_order_acquire)) larecomp::EndProcessNow(kMetDestroyed);
    return flat.find(name) != flat.end();
  }
};

Table& PlainTable() {
  static Table t;  // an ordinary function-local static: destroyed by the C runtime's exit
  return t;
}

void StartWatchdog() {
  std::thread([] {
    std::this_thread::sleep_for(std::chrono::seconds(10));
    larecomp::EndProcessNow(kWatchdog);
  }).detach();
}

// ---- the writer of the queued-write checks: a thread that writes the queue every 3 s, a destructor that would write the rest
struct QueuedWriter {
  std::mutex mutex;
  std::vector<std::string> queue;
  std::string path;

  void Push(const std::string& line) {
    std::lock_guard<std::mutex> lock(mutex);
    queue.push_back(line);
  }
  void Drain() {
    std::vector<std::string> take;
    {
      std::lock_guard<std::mutex> lock(mutex);
      take.swap(queue);
    }
    if (take.empty()) return;
    std::ofstream out(path, std::ios::app | std::ios::binary);
    for (const std::string& line : take) out << line << "\n";
    out.flush();
  }
};

QueuedWriter* g_writer = nullptr;  // never freed: the hook is a plain function pointer
void DrainHook() { if (g_writer) g_writer->Drain(); }

// ---- the order check's hooks write into a file named by g_order_path
std::string g_order_path;
uint32_t g_helper_id = 0;
void AppendOrder(const char* word) {
  std::ofstream out(g_order_path, std::ios::app | std::ios::binary);
  out << word << "\n";
}
void OrderFlush1() { AppendOrder("flush1"); }
void OrderThrows() { AppendOrder("throws"); throw std::runtime_error("a hook that fails"); }
void OrderFlush3() { AppendOrder("flush3"); }
void OrderNote() { AppendOrder("note"); }
void OrderHangs() {  // a hook that never returns (a full disk, a scanner, a lock a stuck thread holds)
  AppendOrder("hang-start");
  for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
}
void OrderBefore() { AppendOrder("before"); }
void OrderAfter(const larecomp::exitfast::Report& report) { AppendOrder(report.ran == 1 ? "after ran=1" : "after ran=other"); }

// ---- the children
int RunRace(bool fast, const char* flag_path) {
  Table& table = PlainTable();
  std::atomic<bool>* started = new std::atomic<bool>(false);  // read by the straggler after main's frame is gone: not on the stack
  std::thread([&table, started] {
    started->store(true, std::memory_order_release);
    for (;;) table.Find("gpu.driver");
  }).detach();
  StartWatchdog();
  while (!started->load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  larecomp::exitfast::Arm(fast);
  (void)flag_path;
  return larecomp::exitfast::Finish(0);  // fast: the process ends here. legacy: 0 comes back, main returns, the destructors run
}

int RunCode() {
  StartWatchdog();
  larecomp::exitfast::Arm(true);
  return larecomp::exitfast::Finish(42);
}

int RunOrder(const char* path) {
  g_order_path = path;
  StartWatchdog();
  larecomp::exitfast::AddFlush("one", &OrderFlush1);
  larecomp::exitfast::AddFlush("throws", &OrderThrows);
  larecomp::exitfast::AddFlush("three", &OrderFlush3);
  larecomp::exitfast::SetNote(&OrderNote);
  larecomp::exitfast::Arm(true);
  return larecomp::exitfast::Finish(0);
}

// The shutdown hangs inside the second hook (on the exiting thread); the watchdog (this thread, 300 ms later) ends the process.
int RunHangOtherThread(const char* path) {
  g_order_path = path;
  StartWatchdog();
  larecomp::exitfast::AddFlush("one", &OrderFlush1);
  larecomp::exitfast::AddFlush("hangs", &OrderHangs);
  larecomp::exitfast::AddFlush("three", &OrderFlush3);
  larecomp::exitfast::SetNote(&OrderNote);
  larecomp::exitfast::Arm(true);
  std::thread([] { larecomp::exitfast::EndNow(0); }).detach();  // flush1, then stuck in the hook that hangs
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  larecomp::exitfast::EndAfterHang(larecomp::exitfast::kWatchdogExitCode, 2000, &OrderBefore, &OrderAfter);
}

// No other thread: the helper itself runs into the hook that never returns, and the watcher gives up after its bound.
int RunHangInHelper(const char* path) {
  g_order_path = path;
  StartWatchdog();
  larecomp::exitfast::AddFlush("hangs", &OrderHangs);
  larecomp::exitfast::AddFlush("three", &OrderFlush3);
  larecomp::exitfast::SetNote(&OrderNote);
  larecomp::exitfast::EndAfterHang(larecomp::exitfast::kWatchdogExitCode, 300, &OrderBefore, &OrderAfter);
}

// ---- the thread report's failure modes. `before` is the report (or a stand-in for it), `rescue` what lets go of a thread a stuck report left suspended.
void OrderBeforeThrows() {
  AppendOrder("before-throws");
  throw std::runtime_error("a report that fails");
}
void OrderBeforeNeverReturns() {
  AppendOrder("before-never-returns");
  for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
}
void OrderRescue() { AppendOrder("rescue"); }
void OrderRescueThrows() {
  AppendOrder("rescue-throws");
  throw std::runtime_error("a rescue that fails");
}
void OrderRescueNeverReturns() {
  AppendOrder("rescue-never-returns");
  for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
}
void OrderBeforeThrowsAnInt() {
  AppendOrder("before-throws-int");
  throw 42;  // not a std::exception
}
void OrderAfterThrows(const larecomp::exitfast::Report&) {
  AppendOrder("after-throws");
  throw std::runtime_error("an after hook that fails");
}

// A fake operating system for the real report (hang_report.h Run): two threads, the first (the main one) is read first. What its Capture does is the case: it
// faults, or it never returns while the thread is suspended. Every call writes a line, so the file says what happened and in which order.
class MiniOps final : public larecomp::hangreport::Ops {
 public:
  enum class Mode { kFaults, kStalls };
  explicit MiniOps(Mode mode) : mode_(mode) {}
  bool SuspendsThreads() const override { return true; }
  uint32_t CurrentThreadId() override { return 1; }
  int64_t NowMs() override { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
  int ListThreads(uint32_t* tids, int, int* total) override {
    tids[0] = 10;
    tids[1] = 11;
    *total = 2;
    return 2;
  }
  void Describe(larecomp::hangreport::ThreadRow& row) override { row.os = row.tid; }
  void ListModules(larecomp::hangreport::Report& report) override { report.modules_used = 0; }
  bool Suspend(larecomp::hangreport::ThreadRow& row) override {
    AppendOrder(("suspend:" + std::to_string(row.tid)).c_str());
    return true;
  }
  bool Capture(larecomp::hangreport::ThreadRow& row) override {
    if (row.tid != 10) return true;  // the second thread reads fine
    if (mode_ == Mode::kFaults) {
      AppendOrder("capture:fault");
      volatile int* nowhere = reinterpret_cast<volatile int*>(8);
      *nowhere = 1;  // an access violation inside the capture, as an unwind through a bad frame would make
      return true;
    }
    AppendOrder("capture:stalls");
    for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
  }
  void Resume(larecomp::hangreport::ThreadRow& row) override { AppendOrder(("resume:" + std::to_string(row.tid)).c_str()); }
  void Close(larecomp::hangreport::ThreadRow&) override {}
  bool Symbolize(uint64_t, bool, char*, size_t) override { return false; }

 private:
  Mode mode_;
};

MiniOps* g_mini = nullptr;
larecomp::hangreport::Report* g_mini_report = nullptr;  // both never freed: a stuck report may still use them while the process ends

void OrderTheReport() {
  class Quiet final : public larecomp::hangreport::Sink {
   public:
    void Line(const char*) override {}
  } sink;
  larecomp::hangreport::Options options;
  options.budget_ms = 500;
  options.capture_ms = 300;
  options.main_tid = 10;
  larecomp::hangreport::Run(*g_mini, *g_mini_report, options, sink);
  AppendOrder("report-returned");
}
void OrderLetGoOfTheReport() {
  larecomp::hangreport::ResumeSuspended(*g_mini, *g_mini_report);
  AppendOrder("rescue");
}

// `before` runs and fails in one of four ways; the hooks one and three are registered, the helper waits for `before` 300 ms.
int RunReportFails(const char* mode, const char* path) {
  g_order_path = path;
  StartWatchdog();
  larecomp::exitfast::AddFlush("one", &OrderFlush1);
  larecomp::exitfast::AddFlush("three", &OrderFlush3);
  larecomp::exitfast::Hook before = &OrderBeforeThrows;
  larecomp::exitfast::Hook rescue = &OrderRescue;
  void (*after)(const larecomp::exitfast::Report&) = &OrderAfter;
  if (std::strcmp(mode, "report-never-returns") == 0) {
    before = &OrderBeforeNeverReturns;
  } else if (std::strcmp(mode, "report-throws-int") == 0) {
    before = &OrderBeforeThrowsAnInt;
  } else if (std::strcmp(mode, "report-and-hook-hang") == 0) {
    before = &OrderBeforeNeverReturns;
    larecomp::exitfast::AddFlush("hangs", &OrderHangs);  // registered last: the report is let go of, the hooks run, and the last one never returns (the watcher ends it)
  } else if (std::strcmp(mode, "report-rescue-throws") == 0) {
    before = &OrderBeforeNeverReturns;
    rescue = &OrderRescueThrows;
  } else if (std::strcmp(mode, "report-rescue-never-returns") == 0) {
    before = &OrderBeforeNeverReturns;
    rescue = &OrderRescueNeverReturns;
  } else if (std::strcmp(mode, "report-after-throws") == 0) {
    before = &OrderBefore;
    after = &OrderAfterThrows;
  } else if (std::strcmp(mode, "report-faults") == 0 || std::strcmp(mode, "report-stalls") == 0) {
    g_mini = new MiniOps(std::strcmp(mode, "report-faults") == 0 ? MiniOps::Mode::kFaults : MiniOps::Mode::kStalls);
    g_mini_report = new larecomp::hangreport::Report();
    before = &OrderTheReport;
    rescue = &OrderLetGoOfTheReport;
  }
  larecomp::exitfast::EndAfterHang(larecomp::exitfast::kWatchdogExitCode, 2000, before, after, 300, rescue);
}

// ---- the close's own threads
struct RefusesThreads {
  bool operator()(std::function<void()>) const noexcept { return false; }
};
struct ThrowsOnStart {  // a starter that fails the way an allocation does
  bool operator()(std::function<void()>) const { throw std::bad_alloc(); }
};

void AppendNumber(const char* word, unsigned long long value) {
  const std::string text = std::string(word) + "=" + std::to_string(value);
  AppendOrder(text.c_str());
}
void OrderWritesTheIds() {  // `before`, on its own thread: the helper's id as the report is given it, and whether it is told to leave that thread alone
  AppendNumber("before-thread-is-the-helper", larecomp::exitfast::detail::ThisThreadId() == larecomp::exitfast::HelperThreadId() ? 1 : 0);
  AppendNumber("helper-is-close", larecomp::exitfast::IsCloseThread(larecomp::exitfast::HelperThreadId()) ? 1 : 0);
  AppendNumber("helper-id-known", larecomp::exitfast::HelperThreadId() != 0 ? 1 : 0);
  AppendNumber("zero-is-close", larecomp::exitfast::IsCloseThread(0) ? 1 : 0);
  g_helper_id = larecomp::exitfast::HelperThreadId();
}
void OrderFlushWritesItsThread() { AppendNumber("hook-thread-is-the-helper", larecomp::exitfast::detail::ThisThreadId() == g_helper_id ? 1 : 0); }
void OrderRescueWritesItsThread() {
  g_helper_id = larecomp::exitfast::HelperThreadId();
  AppendNumber("rescue-thread-is-close", larecomp::exitfast::IsCloseThread(larecomp::exitfast::detail::ThisThreadId()) ? 1 : 0);
  AppendNumber("rescue-thread-is-not-the-helper", larecomp::exitfast::detail::ThisThreadId() != larecomp::exitfast::HelperThreadId() ? 1 : 0);
}
int RunCloseThreadIds(const char* mode, const char* path) {
  g_order_path = path;
  StartWatchdog();
  larecomp::exitfast::AddFlush("thread", &OrderFlushWritesItsThread);
  if (std::strcmp(mode, "ids-helper") == 0) larecomp::exitfast::EndAfterHang(larecomp::exitfast::kWatchdogExitCode, 2000, &OrderWritesTheIds, nullptr, 300, nullptr);
  // ids-rescue: the report never returns, the rescue is told its own thread is the close's
  larecomp::exitfast::EndAfterHang(larecomp::exitfast::kWatchdogExitCode, 2000, &OrderBeforeNeverReturns, nullptr, 300, &OrderRescueWritesItsThread);
}

// The report's thread cannot be started: `before` is skipped (it never runs on the helper), the hooks run, and `after` is told.
void OrderAfterSaysSkipped(const larecomp::exitfast::Report& report) { AppendOrder(report.before_skipped ? "after skipped=1" : "after skipped=0"); }
// The allocation of the helper's shared state is refused (the first allocation of EndAfterHang, in the main thread): there is no helper, no hook runs, and the process still ends
// at once with the watchdog's status, not with the crash status of an exception that left a noexcept-like path.
int RunSharedRefused(const char* path) {
  g_order_path = path;
  StartWatchdog();
  larecomp::exitfast::AddFlush("one", &OrderFlush1);
  t_fail_next_allocation = true;
  larecomp::exitfast::EndAfterHang(larecomp::exitfast::kWatchdogExitCode, 2000, &OrderBefore, &OrderAfterSaysSkipped, 300, &OrderRescue);
}

int RunBeforeRefused(const char* path) {
  g_order_path = path;
  StartWatchdog();
  larecomp::exitfast::AddFlush("one", &OrderFlush1);
  larecomp::exitfast::EndAfterHangWith(RefusesThreads{}, larecomp::exitfast::kWatchdogExitCode, 2000, &OrderBefore, &OrderAfterSaysSkipped, 300, &OrderRescue);
}

#if defined(_WIN32)
// What the report once did to the helper: stops it. It is stopped for good (nothing resumes it), `before` returns, and the process still ends at the watcher's bound with the
// watchdog's status: the watcher waits for a flag with no lock, so a stopped helper (which may hold any lock it likes) cannot hold it.
void OrderFreezesTheHelper() {
  HANDLE helper = OpenThread(THREAD_SUSPEND_RESUME, FALSE, larecomp::exitfast::HelperThreadId());
  if (helper) SuspendThread(helper);
  AppendOrder(helper ? "froze-helper" : "could-not-freeze-helper");
}
int RunHelperFrozen(const char* path) {
  g_order_path = path;
  StartWatchdog();
  larecomp::exitfast::AddFlush("one", &OrderFlush1);
  larecomp::exitfast::EndAfterHang(larecomp::exitfast::kWatchdogExitCode, 700, &OrderFreezesTheHelper, &OrderAfter, 300, nullptr);
}
#endif

int RunLegacyFlush(const char* path) {
  g_order_path = path;
  StartWatchdog();
  larecomp::exitfast::AddFlush("one", &OrderFlush1);
  larecomp::exitfast::SetNote(&OrderNote);  // the note is the app's atexit handler on this path: Finish does not run it
  larecomp::exitfast::Arm(false);
  return larecomp::exitfast::Finish(5);  // off: the code comes back, after the hook
}

// The off switch with the app's own note call (LarecompApp::FinishProcess): the note runs once, before the code comes back, however often it is asked.
int RunLegacyNote(const char* path) {
  g_order_path = path;
  StartWatchdog();
  larecomp::exitfast::AddFlush("one", &OrderFlush1);
  larecomp::exitfast::SetNote(&OrderNote);
  larecomp::exitfast::Arm(false);
  const int code = larecomp::exitfast::Finish(6);
  larecomp::exitfast::RunNote();
  larecomp::exitfast::RunNote();
  return code;
}

int RunQueued(bool with_hook, const char* path) {
  StartWatchdog();
  g_writer = new QueuedWriter();
  g_writer->path = path;
  std::thread([] {  // the writer's own thread: it would write the queue 3 s from now
    for (;;) {
      std::this_thread::sleep_for(std::chrono::seconds(3));
      g_writer->Drain();
    }
  }).detach();
  for (int i = 1; i <= 5; ++i) g_writer->Push("line " + std::to_string(i));
  if (with_hook) larecomp::exitfast::AddFlush("queued writer", &DrainHook);
  larecomp::exitfast::Arm(true);
  return larecomp::exitfast::Finish(0);  // right now: 5 lines queued, nothing written yet
}

int RunStdio(bool through_finish, const char* path) {
  StartWatchdog();
  std::FILE* file = std::fopen(path, "wb");
  if (!file) return 3;
  std::fprintf(file, "the last line of a stdio stream\n");  // buffered: nothing of it is in the file yet
  larecomp::exitfast::Arm(true);
  if (through_finish) return larecomp::exitfast::Finish(0);
  larecomp::EndProcessNow(0);  // what the exit paths did before: no flush
}

// ---- the parent
int Spawn(const char* self, const char* mode, const std::string& path) {
  const std::string quoted = "\"" + path + "\"";
#if defined(_WIN32)
  return static_cast<int>(_spawnlp(_P_WAIT, self, self, mode, quoted.c_str(), nullptr));
#else
  const pid_t pid = fork();
  if (pid == 0) {
    execl(self, self, mode, path.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  int status = 0;
  if (pid < 0 || waitpid(pid, &status, 0) < 0) return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

std::string ReadAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

std::string Strip(std::string text) {
  text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
  return text;
}

template <int N>
void Filler() {}  // a distinct function for each N

template <int... Is>
int FillTable(std::integer_sequence<int, Is...>) {
  int accepted = 0;
  ((accepted += larecomp::exitfast::AddFlush("filler", &Filler<Is>) ? 1 : 0), ...);
  return accepted;
}

void CheckTable() {
  using namespace larecomp::exitfast;
  static int ran_a = 0, ran_b = 0, ran_c = 0;
  static std::string order;
  auto a = [] { ++ran_a; order += "a"; };
  auto b = [] { ++ran_b; order += "b"; throw 1; };
  auto c = [] { ++ran_c; order += "c"; };
  CHECK(!AddFlush("null", nullptr));
  CHECK(AddFlush("a", +a));
  CHECK(AddFlush("a again", +a));  // the same function: kept once, reported as added
  CHECK(AddFlush("b", +b));
  CHECK(AddFlush("c", +c));
  Report r = RunFlushes();
  CHECK(r.ran == 2);    // a and c
  CHECK(r.threw == 1);  // b
  CHECK(order == "abc");  // in the order added; the throwing one did not stop c
  CHECK(ran_a == 1 && ran_b == 1 && ran_c == 1);
  Report again = RunFlushes();
  CHECK(again.ran == 0 && again.threw == 0);  // once each
  CHECK(ran_a == 1 && ran_b == 1 && ran_c == 1);
  CHECK(r.ms >= 0);
  // the table holds 32: three are in, 29 more fit, the next ones are refused
  CHECK(FillTable(std::make_integer_sequence<int, 40>{}) == 29);
  CHECK(Armed());         // the default is on
  Arm(false);
  CHECK(!Armed());
  CHECK(Finish(7) == 7);  // off: the code comes back and the process goes on
  Arm(true);
  CHECK(Armed());
}

// The pieces of EndAfterHang that can be run in this process: the lock-free wait, and a `before` whose thread cannot be started.
std::atomic<int> g_hook_runs{0};
void CountingHook() { g_hook_runs.fetch_add(1); }
struct StartsOnlyTheFirst {  // the report's thread starts, the rescue's does not
  std::shared_ptr<int> started = std::make_shared<int>(0);
  bool operator()(std::function<void()> body) const noexcept {
    if ((*started)++ != 0) return false;
    return larecomp::exitfast::detail::StartDetached{}(std::move(body));
  }
};
void NeverReturnsQuietly() {
  for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
}

void CheckTheWait() {
  using namespace larecomp::exitfast::detail;
  const auto ms_since = [](std::chrono::steady_clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t).count();
  };
  // a flag that is set already, or set by another thread soon, ends the wait at once; one that is never set ends it at the bound, and a bound of nothing returns at once
  std::atomic<bool> set{true};
  auto t0 = std::chrono::steady_clock::now();
  CHECK(WaitForFlag(set, 5000) && ms_since(t0) < 500);
  std::atomic<bool> later{false};
  std::thread setter([&later] {
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    later.store(true, std::memory_order_release);
  });
  t0 = std::chrono::steady_clock::now();
  CHECK(WaitForFlag(later, 5000));
  CHECK(ms_since(t0) >= 40 && ms_since(t0) < 1500);
  setter.join();
  std::atomic<bool> never{false};
  t0 = std::chrono::steady_clock::now();
  CHECK(!WaitForFlag(never, 150));
  CHECK(ms_since(t0) >= 140 && ms_since(t0) < 1500);
  t0 = std::chrono::steady_clock::now();
  CHECK(!WaitForFlag(never, 0) && !WaitForFlag(never, -5) && ms_since(t0) < 500);
  // A thread that holds a lock for ever does not hold the wait: the wait has no lock to ask for (the watcher's final wait is this call).
  std::mutex held_for_ever;
  std::thread holder([&held_for_ever] {
    held_for_ever.lock();
    std::this_thread::sleep_for(std::chrono::seconds(3));
    held_for_ever.unlock();
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  t0 = std::chrono::steady_clock::now();
  CHECK(!WaitForFlag(never, 120) && ms_since(t0) < 1500);
  holder.join();

  // `before` whose thread cannot be started: it is skipped (false), never run here, and the rescue is not asked for either
  g_hook_runs = 0;
  auto* shared = new HangShared();
  CHECK(!RunBeforeBounded(shared, &CountingHook, 100, &CountingHook, RefusesThreads{}));
  CHECK(g_hook_runs == 0);
  // the same call with threads that start: it runs, on a thread of its own, and is waited for
  auto* shared2 = new HangShared();
  CHECK(RunBeforeBounded(shared2, &CountingHook, 2000, nullptr));
  CHECK(g_hook_runs == 1 && shared2->before_done.load());
  // a report that times out and a rescue that cannot start: the helper goes on (true), the rescue never ran
  g_hook_runs = 0;
  auto* shared3 = new HangShared();
  t0 = std::chrono::steady_clock::now();
  CHECK(RunBeforeBounded(shared3, &NeverReturnsQuietly, 100, &CountingHook, StartsOnlyTheFirst{}));
  CHECK(g_hook_runs == 0 && !shared3->before_done.load() && !shared3->rescue_done.load() && ms_since(t0) < 2000);
  // the rescue's thread id is published as it starts
  auto* shared4 = new HangShared();
  g_close_threads.rescue.store(0);
  CHECK(RunBeforeBounded(shared4, &NeverReturnsQuietly, 100, &CountingHook));
  CHECK(shared4->rescue_done.load() && g_hook_runs == 1);
  if (ThisThreadId() != 0) CHECK(larecomp::exitfast::IsCloseThread(g_close_threads.rescue.load()));
  CHECK(!larecomp::exitfast::IsCloseThread(0));

  // A thread that cannot be made, whatever the reason, is a `before` that was skipped: a starter that throws, and an allocation that fails on the way (the std::function
  // that carries the thread's body is made at the call, inside the try: a standard library whose inline buffer is smaller than the body allocates for it, and an exception
  // out of a noexcept function would end the process instead of skipping the report).
  g_hook_runs = 0;
  CHECK(!RunBeforeBounded(new HangShared(), &CountingHook, 100, &CountingHook, ThrowsOnStart{}));
  CHECK(RunOnThreadBounded(new HangShared(), &CountingHook, &HangShared::before_done, 100, nullptr, ThrowsOnStart{}) == Ran::kNotStarted);
  CHECK(g_hook_runs == 0);
  bool body_allocates = false;
  {
    void* a = &g_hook_runs;
    void* b = &g_hook_runs;
    void* c = &g_hook_runs;
    void* d = &g_hook_runs;
    t_fail_next_allocation = true;
    try {
      std::function<void()> body([a, b, c, d]() { (void)a, (void)b, (void)c, (void)d; });  // the size of the thread's body
      (void)body;
    } catch (const std::bad_alloc&) {
      body_allocates = true;
    }
    t_fail_next_allocation = false;
  }
  std::printf("the thread's body %s in this standard library's std::function; the next allocation is refused at the call\n", body_allocates ? "does not fit" : "fits");
  auto* shared_for_refusal = new HangShared();
  t_fail_next_allocation = true;
  const Ran refused = RunOnThreadBounded(shared_for_refusal, &CountingHook, &HangShared::before_done, 100);
  t_fail_next_allocation = false;
  CHECK(refused == Ran::kNotStarted && g_hook_runs == 0);
}

void CheckDeviceTeardown() {
  using mcla::gpu::ShouldSkipDeviceTeardown;
  int probes = 0;
  const auto healthy = [&] { ++probes; return false; };
  const auto lost = [&] { ++probes; return true; };

  CHECK(!ShouldSkipDeviceTeardown(false, true, false, healthy));  // skipping disabled
  CHECK(!ShouldSkipDeviceTeardown(true, false, false, healthy));  // CRT exit or startup cleanup
  CHECK(!ShouldSkipDeviceTeardown(true, true, true, healthy));  // validation and debug runs
  CHECK(probes == 0);  // those paths leave the loss check to the orderly teardown

  CHECK(!ShouldSkipDeviceTeardown(true, true, false, lost));
  CHECK(probes == 1);
  CHECK(ShouldSkipDeviceTeardown(true, true, false, healthy));
  CHECK(probes == 2);

  using mcla::gpu::ReleasesDeviceAtExit;
  using mcla::gpu::DeviceTeardown;
  using mcla::gpu::PlanDeviceTeardown;
  for (bool skip_enabled : {false, true}) {
    for (bool fast_exit : {false, true}) {
      for (bool diagnostics : {false, true}) {
        CHECK(ReleasesDeviceAtExit(skip_enabled, fast_exit, diagnostics) ==
              !ShouldSkipDeviceTeardown(skip_enabled, fast_exit, diagnostics, healthy));
        CHECK(PlanDeviceTeardown(true, skip_enabled, fast_exit, diagnostics) ==
              DeviceTeardown::kRetainLostDevice);
        CHECK(PlanDeviceTeardown(false, skip_enabled, fast_exit, diagnostics) ==
              (skip_enabled && fast_exit && !diagnostics ? DeviceTeardown::kLeaveFinalObjects
                                                         : DeviceTeardown::kOrderly));
      }
    }
  }

  using mcla::gpu::PlanRetainedWindowTeardown;
  const auto healthy_retained = PlanRetainedWindowTeardown(false, true, true, false);
  CHECK(healthy_retained.detach_latency && healthy_retained.drain_queues);
  CHECK(healthy_retained.CanReleaseSwapChain(true, true));
  CHECK(!healthy_retained.CanReleaseSwapChain(true, false));  // GPU still owns presents
  CHECK(!healthy_retained.CanReleaseSwapChain(false, true));  // latency still owns the chain
  const auto healthy_dxgi = PlanRetainedWindowTeardown(false, true, false, false);
  CHECK(!healthy_dxgi.detach_latency && !healthy_dxgi.drain_queues);
  CHECK(!healthy_dxgi.CanReleaseSwapChain(true, true));
  const auto stalled = PlanRetainedWindowTeardown(false, false, true, false);
  CHECK(!stalled.detach_latency && !stalled.drain_queues);
  CHECK(!stalled.CanReleaseSwapChain(true, true));
  const auto presenting = PlanRetainedWindowTeardown(true, false, true, false);
  CHECK(!presenting.detach_latency && !presenting.CanReleaseSwapChain(true, false));
  const auto dxgi = PlanRetainedWindowTeardown(true, true, false, false);
  CHECK(dxgi.detach_latency && !dxgi.CanReleaseSwapChain(true, false));
  const auto native_vulkan = PlanRetainedWindowTeardown(true, true, true, false);
  CHECK(native_vulkan.detach_latency && !native_vulkan.drain_queues);
  CHECK(native_vulkan.CanReleaseSwapChain(true, false));
  CHECK(!native_vulkan.CanReleaseSwapChain(false, true));
  const auto streamline = PlanRetainedWindowTeardown(true, true, true, true);
  CHECK(streamline.detach_latency && !streamline.CanReleaseSwapChain(true, false));
  const auto healthy_streamline = PlanRetainedWindowTeardown(false, true, true, true);
  CHECK(healthy_streamline.detach_latency && !healthy_streamline.drain_queues);
  CHECK(!healthy_streamline.CanReleaseSwapChain(true, true));
}

void CheckShutdownLossProbes() {
  using mcla::gpu::JoinUnlessDeviceLost;
  using mcla::gpu::RetainRendererOnStopTimeout;

  int timeout_probes = 0;
  const auto probe_on_timeout = [&] { ++timeout_probes; };
  CHECK(!RetainRendererOnStopTimeout(true, probe_on_timeout));
  CHECK(timeout_probes == 0);
  CHECK(RetainRendererOnStopTimeout(false, probe_on_timeout));
  CHECK(timeout_probes == 1);

  int join_probes = 0;
  int joins = 0;
  const auto probe_before_join = [&](const char* checkpoint) {
    CHECK(std::strcmp(checkpoint, "pipeline join") == 0);
    return ++join_probes == 2;  // the device was removed between two joins
  };
  const auto join = [&] {
    CHECK(join_probes == 1);
    ++joins;
  };
  CHECK(JoinUnlessDeviceLost("pipeline join", probe_before_join, join));
  CHECK(!JoinUnlessDeviceLost("pipeline join", probe_before_join, join));
  CHECK(join_probes == 2 && joins == 1);
}

void CheckGuestRecordSaveAtExit() {
  using mcla::gpu::CanSaveGuestRecordsAtExit;
  using mcla::gpu::PipelineAutosave;
  using mcla::gpu::PipelineAutosaveFor;
  CHECK(CanSaveGuestRecordsAtExit(PipelineAutosave::kIdle));
  CHECK(PipelineAutosaveFor(false) == PipelineAutosave::kDriverCache);
  CHECK(CanSaveGuestRecordsAtExit(PipelineAutosaveFor(false)));
  CHECK(PipelineAutosaveFor(true) == PipelineAutosave::kGuestRecords);
  CHECK(!CanSaveGuestRecordsAtExit(PipelineAutosaveFor(true)));
}

void CheckPipelineBuildGate() {
  using Gate = mcla::gpu::PipelineBuildGate;
  using mcla::gpu::RetainRendererAtExit;
  Gate idle;
  const uint32_t no_work = idle.Close();
  CHECK(no_work == 0);
  CHECK(!RetainRendererAtExit(false, no_work, false));
  CHECK(RetainRendererAtExit(false, no_work, true));  // autosave can still be writing its file
  CHECK(RetainRendererAtExit(true, no_work, false));
  CHECK(!Gate::Attempt(idle));

  Gate busy;
  {
    const Gate::Attempt graphics(busy);
    CHECK(bool(graphics));
    {
      const Gate::Attempt compute(busy);
      CHECK(bool(compute));
      const uint32_t admitted = busy.Close();
      CHECK(admitted == 2);
      CHECK(RetainRendererAtExit(false, admitted, false));
      CHECK(RetainRendererAtExit(true, admitted, true));
      CHECK(!Gate::Attempt(busy));
    }
    CHECK(busy.Close() == 1);
  }
  CHECK(busy.Close() == 0);
  CHECK(!Gate::Attempt(busy));
}

void CheckConcurrentPipelineBuildGate() {
  using Gate = mcla::gpu::PipelineBuildGate;
  constexpr int kWorkers = 6;
  Gate gate;
  std::latch ready(kWorkers), race(1), reported(kWorkers), closed(1);
  std::atomic<uint32_t> inside{0}, missed_open{0}, entered_closed{0};
  std::vector<std::thread> workers;
  for (int i = 0; i < kWorkers; ++i) {
    workers.emplace_back([&] {
      for (int n = 0; n < 64; ++n) {
        if (!Gate::Attempt(gate)) ++missed_open;
      }
      {
        const Gate::Attempt held(gate);
        inside += bool(held);
        ready.count_down();
        race.wait();
        const Gate::Attempt racing(gate);
        inside += bool(racing);
        reported.count_down();
        // A successful attempt remains inside until the close count is checked.
        closed.wait();
      }
      for (int n = 0; n < 64; ++n) {
        if (Gate::Attempt(gate)) ++entered_closed;
      }
    });
  }
  ready.wait();
  CHECK(missed_open == 0);
  CHECK(inside == kWorkers);
  race.count_down();
  const uint32_t admitted = gate.Close();
  reported.wait();
  CHECK(admitted == inside);
  closed.count_down();
  for (auto& worker : workers) worker.join();
  CHECK(entered_closed == 0);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 3 && std::strcmp(argv[1], "legacy") == 0) return RunRace(false, argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "fast") == 0) return RunRace(true, argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "code") == 0) return RunCode();
  if (argc >= 3 && std::strcmp(argv[1], "order") == 0) return RunOrder(argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "legacy-flush") == 0) return RunLegacyFlush(argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "legacy-note") == 0) return RunLegacyNote(argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "hang-other") == 0) return RunHangOtherThread(argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "hang-helper") == 0) return RunHangInHelper(argv[2]);
  if (argc >= 3 && std::strncmp(argv[1], "report-", 7) == 0) return RunReportFails(argv[1], argv[2]);
  if (argc >= 3 && std::strncmp(argv[1], "ids-", 4) == 0) return RunCloseThreadIds(argv[1], argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "before-refused") == 0) return RunBeforeRefused(argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "shared-refused") == 0) return RunSharedRefused(argv[2]);
#if defined(_WIN32)
  if (argc >= 3 && std::strcmp(argv[1], "helper-frozen") == 0) return RunHelperFrozen(argv[2]);
#endif
  if (argc >= 3 && std::strcmp(argv[1], "queued-hook") == 0) return RunQueued(true, argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "queued-nohook") == 0) return RunQueued(false, argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "stdio-finish") == 0) return RunStdio(true, argv[2]);
  if (argc >= 3 && std::strcmp(argv[1], "stdio-raw") == 0) return RunStdio(false, argv[2]);

  CheckTable();
  CheckTheWait();
  CheckDeviceTeardown();
  CheckShutdownLossProbes();
  CheckGuestRecordSaveAtExit();
  CheckPipelineBuildGate();
  CheckConcurrentPipelineBuildGate();

  std::error_code ec;
  const std::filesystem::path dir = std::filesystem::temp_directory_path(ec) / ("larecomp_exit_fast_test_" + std::to_string(static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count())));
  std::filesystem::create_directories(dir, ec);
  auto file = [&](const char* name) {
    const std::string p = (dir / name).string();
    std::filesystem::remove(p, ec);
    return p;
  };

  // the race
  const int legacy = Spawn(argv[0], "legacy", file("legacy.txt"));
  const int fast = Spawn(argv[0], "fast", file("fast.txt"));
  std::printf("race: legacy %d, fast %d\n", legacy, fast);
  CHECK(legacy == kMetDestroyed);  // the control: the straggler meets the destroyed table after a return from main
  CHECK(fast == 0);                // the fix: the process ends before any destructor can run

  // the code
  const int code = Spawn(argv[0], "code", file("code.txt"));
  std::printf("exit code: %d\n", code);
  CHECK(code == 42);

  // the order
  const std::string order_path = file("order.txt");
  const int order_status = Spawn(argv[0], "order", order_path);
  CHECK(order_status == 0);
  CHECK(Strip(ReadAll(order_path)) == "flush1\nthrows\nflush3\nnote\n");

  // the off switch: the hook runs, the note does not (the atexit handler of the app is the note there), the code comes back
  const std::string legacy_flush_path = file("legacy-flush.txt");
  const int legacy_flush_status = Spawn(argv[0], "legacy-flush", legacy_flush_path);
  std::printf("off switch: status %d, text '%s'\n", legacy_flush_status, Strip(ReadAll(legacy_flush_path)).c_str());
  CHECK(legacy_flush_status == 5);
  CHECK(Strip(ReadAll(legacy_flush_path)) == "flush1\n");

  // the off switch with RunNote (the app's path since 11-24): the note once, after the hook, and the code comes back
  const std::string legacy_note_path = file("legacy-note.txt");
  const int legacy_note_status = Spawn(argv[0], "legacy-note", legacy_note_path);
  std::printf("off switch with the note: status %d, text '%s'\n", legacy_note_status, Strip(ReadAll(legacy_note_path)).c_str());
  CHECK(legacy_note_status == 6);
  CHECK(Strip(ReadAll(legacy_note_path)) == "flush1\nnote\n");

  // the watchdog: the hook the hung thread is inside is skipped, the ones behind it run, the status is the watchdog's own
  CHECK(larecomp::exitfast::kWatchdogExitCode != 0 && larecomp::exitfast::kWatchdogExitCode != 3 && larecomp::exitfast::kWatchdogExitCode != kMetDestroyed &&
        larecomp::exitfast::kWatchdogExitCode != kWatchdog);
  const std::string hang_other_path = file("hang-other.txt");
  const auto hang_t0 = std::chrono::steady_clock::now();
  const int hang_other_status = Spawn(argv[0], "hang-other", hang_other_path);
  const auto hang_other_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - hang_t0).count();
  std::printf("watchdog (a hung hook on another thread): status %d in %lld ms, text '%s'\n", hang_other_status, static_cast<long long>(hang_other_ms),
              Strip(ReadAll(hang_other_path)).c_str());
  CHECK(hang_other_status == larecomp::exitfast::kWatchdogExitCode);
  // flush1 ran on the exiting thread; hang-start is the hook it is stuck in; the helper then runs before, the hook behind the hung one (flush3) and after,
  // in that order; no "flush1" a second time, no second "hang-start", and no "note" (the note says "exiting normally")
  CHECK(Strip(ReadAll(hang_other_path)) == "flush1\nhang-start\nbefore\nflush3\nafter ran=1\n");
  CHECK(hang_other_ms < 6000);  // the process did not wait for the hung hook
  const std::string hang_helper_path = file("hang-helper.txt");
  const auto hang_t1 = std::chrono::steady_clock::now();
  const int hang_helper_status = Spawn(argv[0], "hang-helper", hang_helper_path);
  const auto hang_helper_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - hang_t1).count();
  std::printf("watchdog (the helper stuck in a hook): status %d in %lld ms, text '%s'\n", hang_helper_status, static_cast<long long>(hang_helper_ms),
              Strip(ReadAll(hang_helper_path)).c_str());
  CHECK(hang_helper_status == larecomp::exitfast::kWatchdogExitCode);  // the bound held: not the test's own 10 s watchdog (status 99)
  CHECK(Strip(ReadAll(hang_helper_path)) == "before\nhang-start\n");  // the hooks behind the stuck one and the "after" line never ran
  CHECK(hang_helper_ms < 6000);

  // the thread report may fail without costing the hooks, a suspended thread or the exit code
  {
    struct Case {
      const char* mode;
      const char* what;
      const char* expected;  // the order file
    };
    const Case cases[] = {
        {"report-throws", "a report that throws", "before-throws\nflush1\nflush3\nafter ran=other\n"},
        {"report-never-returns", "a report that never returns", "before-never-returns\nrescue\nflush1\nflush3\nafter ran=other\n"},
        {"report-faults", "a capture that faults", "suspend:10\ncapture:fault\nresume:10\nsuspend:11\nresume:11\nreport-returned\nflush1\nflush3\nafter ran=other\n"},
        {"report-stalls", "a capture that never returns, a thread suspended", "suspend:10\ncapture:stalls\nresume:10\nrescue\nflush1\nflush3\nafter ran=other\n"},
        {"report-throws-int", "a report that throws something that is not a std::exception", "before-throws-int\nflush1\nflush3\nafter ran=other\n"},
        {"report-and-hook-hang", "a report that never returns and a hook that never returns", "before-never-returns\nrescue\nflush1\nflush3\nhang-start\n"},
        {"report-rescue-throws", "a report that never returns and a rescue that throws", "before-never-returns\nrescue-throws\nflush1\nflush3\nafter ran=other\n"},
        {"report-rescue-never-returns", "a report that never returns and a rescue that never returns", "before-never-returns\nrescue-never-returns\nflush1\nflush3\nafter ran=other\n"},
        {"report-after-throws", "an `after` hook that throws", "before\nflush1\nflush3\nafter-throws\n"},
    };
    for (const Case& c : cases) {
      if (std::strcmp(c.mode, "report-faults") == 0 && !larecomp::guarded::kContainsFaults) {
        std::printf("SKIPPED %s: this build has no structured exceptions to contain a fault with\n", c.what);
        continue;
      }
      const std::string path = file((std::string(c.mode) + ".txt").c_str());
      const auto t0 = std::chrono::steady_clock::now();
      const int status = Spawn(argv[0], c.mode, path);
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
      std::printf("report fails (%s): status %d in %lld ms, text '%s'\n", c.what, status, static_cast<long long>(ms), Strip(ReadAll(path)).c_str());
      CHECK(status == larecomp::exitfast::kWatchdogExitCode);  // 124, not a crash code, not the test's own watchdog
      CHECK(Strip(ReadAll(path)) == c.expected);                // the hooks ran, in order, once; a suspended thread was resumed
      CHECK(ms < 6000);
    }
  }

  // the close's own threads: the report is given the helper's id (the helper is the thread that runs the hooks), and the rescue's thread is the close's
  {
    const std::string ids_path = file("ids-helper.txt");
    const int status = Spawn(argv[0], "ids-helper", ids_path);
    const std::string text = Strip(ReadAll(ids_path));
    std::printf("the helper's id: status %d, text '%s'\n", status, text.c_str());
    CHECK(status == larecomp::exitfast::kWatchdogExitCode);
    const bool has_ids = larecomp::exitfast::detail::ThisThreadId() != 0;  // false on a platform with no thread id: nothing to publish
    if (has_ids) {
      CHECK(text == "before-thread-is-the-helper=0\nhelper-is-close=1\nhelper-id-known=1\nzero-is-close=0\nhook-thread-is-the-helper=1\n");
    } else {
      std::printf("SKIPPED the helper's id: this platform has no thread id\n");
    }
    const std::string rescue_path = file("ids-rescue.txt");
    const int rescue_status = Spawn(argv[0], "ids-rescue", rescue_path);
    const std::string rescue_text = Strip(ReadAll(rescue_path));
    std::printf("the rescue's id: status %d, text '%s'\n", rescue_status, rescue_text.c_str());
    CHECK(rescue_status == larecomp::exitfast::kWatchdogExitCode);
    if (has_ids) CHECK(rescue_text == "before-never-returns\nrescue-thread-is-close=1\nrescue-thread-is-not-the-helper=1\nhook-thread-is-the-helper=1\n");
  }
  // the report's thread cannot be started: the report is skipped and the hooks still run, with the process ending at 124
  {
    const std::string refused_path = file("before-refused.txt");
    const int status = Spawn(argv[0], "before-refused", refused_path);
    std::printf("the report's thread refused: status %d, text '%s'\n", status, Strip(ReadAll(refused_path)).c_str());
    CHECK(status == larecomp::exitfast::kWatchdogExitCode);
    CHECK(Strip(ReadAll(refused_path)) == "flush1\nafter skipped=1\n");  // `before` ("before") never ran, on the helper or anywhere
  }
  // the helper's shared state cannot be allocated: no helper, so no hook runs, and the process ends at once with the watchdog's status
  {
    const std::string shared_path = file("shared-refused.txt");
    const int status = Spawn(argv[0], "shared-refused", shared_path);
    std::printf("the helper's shared state refused: status %d, text '%s'\n", status, Strip(ReadAll(shared_path)).c_str());
    CHECK(status == larecomp::exitfast::kWatchdogExitCode);
    CHECK(Strip(ReadAll(shared_path)).empty());
  }
#if defined(_WIN32)
  // a helper that is stopped for good: the process ends at the watcher's bound (700 ms), with the watchdog's status, and the hook behind it never ran
  {
    const std::string frozen_path = file("helper-frozen.txt");
    const auto t0 = std::chrono::steady_clock::now();
    const int status = Spawn(argv[0], "helper-frozen", frozen_path);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("a frozen helper: status %d in %lld ms, text '%s'\n", status, static_cast<long long>(ms), Strip(ReadAll(frozen_path)).c_str());
    CHECK(status == larecomp::exitfast::kWatchdogExitCode);
    CHECK(Strip(ReadAll(frozen_path)) == "froze-helper\n");
    CHECK(ms < 6000);
  }
#endif

  // a write queued just before the exit
  const std::string hook_path = file("queued-hook.txt");
  const std::string nohook_path = file("queued-nohook.txt");
  const int hook_status = Spawn(argv[0], "queued-hook", hook_path);
  const int nohook_status = Spawn(argv[0], "queued-nohook", nohook_path);
  const std::string hook_text = Strip(ReadAll(hook_path));
  const std::string nohook_text = Strip(ReadAll(nohook_path));
  std::printf("queued write: with the hook status %d, %zu bytes; without status %d, %zu bytes\n", hook_status, hook_text.size(), nohook_status, nohook_text.size());
  CHECK(hook_status == 0);
  CHECK(hook_text == "line 1\nline 2\nline 3\nline 4\nline 5\n");  // landed, complete and in order
  CHECK(nohook_status == 0);
  CHECK(nohook_text.empty());  // the control: with no hook the queue dies with the process

  // stdio
  const std::string finish_path = file("stdio-finish.txt");
  const std::string raw_path = file("stdio-raw.txt");
  const int finish_status = Spawn(argv[0], "stdio-finish", finish_path);
  const int raw_status = Spawn(argv[0], "stdio-raw", raw_path);
  std::printf("stdio: through Finish status %d, %zu bytes; raw status %d, %zu bytes\n", finish_status, ReadAll(finish_path).size(), raw_status, ReadAll(raw_path).size());
  CHECK(finish_status == 0);
  CHECK(Strip(ReadAll(finish_path)) == "the last line of a stdio stream\n");
  CHECK(raw_status == 0);
  CHECK(ReadAll(raw_path).empty());  // the control: EndProcessNow alone loses what the stream had buffered

  std::filesystem::remove_all(dir, ec);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
