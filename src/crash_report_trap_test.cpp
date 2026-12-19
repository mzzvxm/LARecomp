// Linux only. Checks what the crash reporter (crash_report_linux.h) does with a trap and with the line that repeats what the
// game's fatal-error routine said (rage_fatal_note.h), by letting a child process die in each way and reading the log it wrote:
//
//   * a trap (SIGTRAP, from a breakpoint instruction) is reported like any other fatal signal and ends the process with it;
//   * the line sits between the title memory line and the code line, for a trap, an abort and a fault alike;
//   * with no fatal recorded there is no such line.
//
// It needs nothing of the game or the SDK. Build and run it with
//   cmake --build <build dir> --target larecomp_crash_report_trap_test, then run <build dir>/larecomp_crash_report_trap_test
// (exit 0 = passed).

#include "crash_report_linux.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace lx = larecomp::crash::lx;
namespace rf = larecomp::rage_fatal;

namespace {

int failures = 0;

void Check(bool condition, const std::string& description) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", description.c_str());
    ++failures;
  }
}

enum class Death { kTrap, kAbort, kNullWrite, kFatalEnd };

const char* Name(Death how) {
  switch (how) {
    case Death::kTrap: return "a trap";
    case Death::kAbort: return "an abort";
    case Death::kNullWrite: return "a write to address 0x10";
    case Death::kFatalEnd: return "the end the game's fatal-error hook makes";
  }
  return "";
}

int ExpectedSignal(Death how) {
  switch (how) {
    case Death::kTrap: return SIGTRAP;
    case Death::kAbort: return SIGABRT;
    case Death::kNullWrite: return SIGSEGV;
    case Death::kFatalEnd: return SIGTRAP;
  }
  return 0;
}

inline void BreakpointInstruction() {
#if defined(__x86_64__)
  asm volatile("int3");
#elif defined(__aarch64__)
  asm volatile("brk #0xf000");
#else
#error "no breakpoint instruction known for this CPU"
#endif
}

// The child: the reporter is installed the way the game installs it, the game's fatal is recorded when asked, then it dies.
[[noreturn]] void Child(const char* log, bool fatal, Death how) {
  const rlimit no_core{0, 0};
  setrlimit(RLIMIT_CORE, &no_core);  // no core file, and no core handler of the machine, for a crash made on purpose
  const int quiet = open("/dev/null", O_WRONLY);
  if (quiet >= 0) dup2(quiet, STDERR_FILENO);
  lx::InstallEarly(log, 0, nullptr, "trap-test");
  lx::InstallLate();
  if (fatal) {
    rf::latest.Record("sysMemMultiAllocator::Free(%p) - Not owned by any known heap?", "", "", "", 0x61234560u, 0, 0);
  }
  switch (how) {
    case Death::kTrap:
      BreakpointInstruction();
      break;
    case Death::kAbort:
      abort();
    case Death::kNullWrite: {
      volatile int* const null_page = reinterpret_cast<volatile int*>(0x10);
      *null_page = 1;
      break;
    }
    case Death::kFatalEnd:
      // What the hook does when it is done: leave its scope.
      { rf::EndAtScopeExit end_here; }
      break;
  }
  _exit(99);
}

std::string ReadAll(const char* path) {
  std::string text;
  if (FILE* file = std::fopen(path, "rb")) {
    char chunk[4096];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof(chunk), file)) > 0) text.append(chunk, got);
    std::fclose(file);
  }
  return text;
}

bool Has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

void Run(const char* log, bool fatal, Death how) {
  const std::string what = std::string(Name(how)) + (fatal ? " after the game's fatal" : " with no fatal");
  if (truncate(log, 0) != 0) {
    Check(false, "the log file could not be emptied for " + what);
    return;
  }
  const pid_t child = fork();
  if (child < 0) {
    Check(false, "fork failed for " + what);
    return;
  }
  if (child == 0) Child(log, fatal, how);
  int status = 0;
  const bool waited = waitpid(child, &status, 0) == child;
  Check(waited && WIFSIGNALED(status) && WTERMSIG(status) == ExpectedSignal(how),
        "the process ends with the signal it died of, for " + what);
  const std::string text = ReadAll(log);
  Check(Has(text, how == Death::kAbort ? "!!! ABORT DETECTED !!!" : "!!! CRASH DETECTED !!!"), "a report is written for " + what);
  if (how == Death::kTrap || how == Death::kFatalEnd) {
    Check(Has(text, "Signal: SIGTRAP (5)"), "a trap is named as one");
    Check(Has(text, "Code: 0x00000005"), "a trap gets a code line");
  }

  const size_t memory = text.find("Title memory");
  const size_t line = text.find("Game fatal: ");
  if (!fatal) {
    Check(line == std::string::npos, "no line about the game's fatal when it was not called, for " + what);
    return;
  }
  Check(line != std::string::npos, "the game's fatal is repeated for " + what);
  if (line == std::string::npos) return;
  Check(Has(text,
            "Game fatal: sysMemMultiAllocator::Free(%p) - Not owned by any known heap? | r4=0x61234560 r5=0x00000000 "
            "r6=0x00000000 | no heap of the game's allocator owns the pointer; it is in 0x50000000-0x6FFFFFFF"),
        "the line has the message, the registers and the reading of the pointer, for " + what);
  Check(memory != std::string::npos && memory < line, "the line follows the title memory line, for " + what);
  const size_t code = text.find(how == Death::kAbort ? "Stack trace:" : "Code: 0x");
  Check(code != std::string::npos && line < code, "the line comes before the code or the stack, for " + what);
}

}  // namespace

int main() {
  const char* dir = std::getenv("TMPDIR");
  std::string path = std::string(dir && *dir ? dir : "/tmp") + "/larecomp-crash-trap-XXXXXX";
  const int fd = mkstemp(path.data());
  if (fd < 0) {
    std::fprintf(stderr, "no temporary file\n");
    return 2;
  }
  close(fd);

  Run(path.c_str(), false, Death::kTrap);
  Run(path.c_str(), true, Death::kTrap);
  Run(path.c_str(), true, Death::kAbort);
  Run(path.c_str(), true, Death::kNullWrite);
  // The end the fatal-error hook makes where the recompiled routine would run on: a trap, with the fatal's line in the report.
  Run(path.c_str(), true, Death::kFatalEnd);

  unlink(path.c_str());
  if (!failures) std::puts("crash_report_trap_test: PASS");
  return failures ? 1 : 0;
}
