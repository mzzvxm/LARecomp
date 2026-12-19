#include "crash_report_macos.h"
#include <rex/logging/logger.h>
#include <rex/platform/exception_handler.h>
#include <rex/platform/process.h>

#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/wait.h>

namespace {
std::atomic<bool> flush_entered{false};
void FlushBufferedLog() {
  flush_entered.store(true, std::memory_order_release);
  usleep(100000);  // Keep the first reporter busy while the second thread faults.
  rex::log::Flush();
}
void RefaultSameThread(int, siginfo_t*, void*) {
  larecomp::crash::mac::FatalSignal(SIGBUS, nullptr, nullptr);
}
int chained_fd = -1;
void FallbackExit(int sig) {
  if (!larecomp::crash::mac::state.reporting.test(std::memory_order_relaxed)) _exit(200 + sig);
  if (chained_fd >= 0) {
    const char byte = 1;
    (void)write(chained_fd, &byte, 1);
  }
}
void InstallTestFallbacks() {
  struct sigaction action{};
  action.sa_handler = &FallbackExit;
  sigemptyset(&action.sa_mask);
  for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &action, nullptr);
}
struct WatchedPage { void* address; size_t size; };
bool HandleWatchedPage(rex::platform::Exception* ex, void* data) {
  const auto* page = static_cast<const WatchedPage*>(data);
  if (ex->GetCode() != rex::platform::Exception::Code::kAccessViolation ||
      ex->GetFaultAddress() != reinterpret_cast<uintptr_t>(page->address)) return false;
  return mprotect(page->address, page->size, PROT_READ | PROT_WRITE) == 0;
}
}  // namespace

int main(int argc, char** argv) {
  using namespace larecomp::crash;
  mac::Report r;
  r.signal = SIGSEGV; r.pc = 0x1234; r.address = 0x20; r.tid = 42; r.pid = 50;
  r.seconds = 0; r.build = "build-id"; r.executable = "/game/app";
  r.image_base = 0x4000; r.image_slide = 123;
  r.frames[0] = 0x1000; r.frames[1] = 0x2000; r.frame_count = 2;
  char storage[4096]; Text text(storage, sizeof(storage)); mac::Format(text, r);
  const std::string formatted(text.data(), text.size());
  for (const std::string_view expected : {
           "[1970-01-01 00:00:00.000] [error] [larecomp.crash] [t42] !!! CRASH DETECTED !!!",
           "Build: build-id", "Main image base: 0x0000000000004000 slide: 123", "Title memory (sampled): unavailable", "Code: 0x0000000B",
           "Access violation: ? at 0x0000000000000020", "Faulting instruction:",
           "Stack trace:", "#00 0x0000000000001000", "#01 0x0000000000002000", "Signal: SIGSEGV (11)", "Thread: t42  process 50", "Executable: /game/app"}) {
    if (formatted.find(expected) == std::string::npos) return 1;
  }
  const char* tmp = std::getenv("TMPDIR");
  if (!tmp) return 2;
  std::string name = std::string(tmp) + "/crash-test-XXXXXX";
  const int fd = mkstemp(name.data());
  if (fd < 0) return 3;
  close(fd);
  if (mac::SetLogFile((name + "/not-a-directory").c_str())) return 14;
  const pid_t child = fork();
  if (child == 0) {
    InstallTestFallbacks();
    if (!mac::Install("test", "/game", 0, true, nullptr)) _exit(4);
    if (!mac::SetLogFile(name.c_str())) _exit(15);
    raise(SIGABRT);
    _exit(5);
  }
  int status = 0;
  if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
      WEXITSTATUS(status) != 128 + SIGABRT) return 6;
  std::ifstream file(name);
  const std::string actual((std::istreambuf_iterator<char>(file)), {});
  if (actual.find("!!! ABORT DETECTED !!! (abort())") == std::string::npos ||
      actual.find("Build: test") == std::string::npos ||
      actual.find("Executable: /game") == std::string::npos) return 7;

  // What the game's fatal-error routine said is one line of the report, between the title memory line and the code line, and
  // there is no such line when the game never called it.
  {
    larecomp::rage_fatal::Note fatal;
    char quiet_storage[4096]; Text quiet_text(quiet_storage, sizeof(quiet_storage)); mac::Format(quiet_text, r, fatal);
    if (std::string(quiet_text.data(), quiet_text.size()).find("Game fatal:") != std::string::npos) return 40;
    fatal.Record("a fatal %s", "alpha", "", "", 0x11111111u, 0x22222222u, 0x33333333u);
    mac::Report trap = r;
    trap.signal = SIGTRAP;
    char fatal_storage[4096]; Text fatal_text(fatal_storage, sizeof(fatal_storage)); mac::Format(fatal_text, trap, fatal);
    const std::string with_fatal(fatal_text.data(), fatal_text.size());
    const size_t memory_at = with_fatal.find("Title memory");
    const size_t line_at = with_fatal.find(
        "Game fatal: a fatal %s | r4=0x11111111 r5=0x22222222 r6=0x33333333 | text arguments: 'alpha'\n");
    const size_t code_at = with_fatal.find("Code: 0x00000005");
    if (memory_at == std::string::npos || line_at == std::string::npos || code_at == std::string::npos ||
        !(memory_at < line_at && line_at < code_at)) return 41;
    if (with_fatal.find("Signal: SIGTRAP (5)") == std::string::npos) return 42;
  }

  // A trap (the end of the game's fatal-error routine on arm64) is reported like any other fatal signal, with the fatal's line.
  {
    const int trap_clear = open(name.c_str(), O_TRUNC | O_WRONLY);
    if (trap_clear < 0) return 43;
    close(trap_clear);
    const pid_t trap_child = fork();
    if (trap_child == 0) {
      InstallTestFallbacks();
      if (!mac::Install("trap", "/game", 0, true, nullptr)) _exit(4);
      if (!mac::SetLogFile(name.c_str())) _exit(15);
      larecomp::rage_fatal::latest.Record("a fatal %s", "alpha", "", "", 0x11111111u, 0x22222222u, 0x33333333u);
      __builtin_debugtrap();
      _exit(5);
    }
    int trap_status = 0;
    if (trap_child < 0 || waitpid(trap_child, &trap_status, 0) != trap_child || !WIFEXITED(trap_status) ||
        WEXITSTATUS(trap_status) != 128 + SIGTRAP) return 44;
    std::ifstream trap_file(name);
    const std::string trap_log((std::istreambuf_iterator<char>(trap_file)), {});
    if (trap_log.find("!!! CRASH DETECTED !!!") == std::string::npos ||
        trap_log.find("Signal: SIGTRAP (5)") == std::string::npos ||
        trap_log.find("Game fatal: a fatal %s | r4=0x11111111") == std::string::npos) return 45;
  }

  // The real SDK must consume a protected-page fault and forward a fatal one.
  const int clear = open(name.c_str(), O_TRUNC | O_WRONLY);
  if (clear < 0) return 16;
  close(clear);
  const pid_t real_sdk = fork();
  if (real_sdk == 0) {
    InstallTestFallbacks();
    if (!mac::Install("sdk", "/game", 0, true, &rex::platform::ReportFatalSignal) ||
        !mac::SetLogFile(name.c_str()) || !rex::platform::InstallCrashReporter({})) _exit(17);
    WatchedPage page{nullptr, static_cast<size_t>(getpagesize())};
    page.address = mmap(nullptr, page.size, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (page.address == MAP_FAILED) _exit(18);
    rex::platform::ExceptionHandler::Install(&HandleWatchedPage, &page);
    *static_cast<volatile char*>(page.address) = 1;  // The SDK consumes this write watch.
    struct stat st{};
    if (stat(name.c_str(), &st) || st.st_size != 0) _exit(19);
    *reinterpret_cast<volatile int*>(0x10) = 1;  // The SDK forwards this fatal fault.
    _exit(20);
  }
  if (real_sdk < 0 || waitpid(real_sdk, &status, 0) != real_sdk || !WIFEXITED(status) ||
      (WEXITSTATUS(status) != 128 + SIGSEGV && WEXITSTATUS(status) != 128 + SIGBUS)) return 21;
  std::ifstream sdk_file(name);
  const std::string sdk_log((std::istreambuf_iterator<char>(sdk_file)), {});
  if (sdk_log.find("!!! CRASH DETECTED !!!") == std::string::npos ||
      sdk_log.find("Build: sdk") == std::string::npos) return 22;

  // The second fault must wait for the first report and its buffered log line.
  const int reset = open(name.c_str(), O_TRUNC | O_WRONLY);
  if (reset < 0) return 23;
  close(reset);
  const pid_t concurrent = fork();
  if (concurrent == 0) {
    InstallTestFallbacks();
    auto sink = rex::log::LogFileSink::Open(name, {});
    if (!sink) _exit(24);
    auto guard = rex::GetLogger().AddSink(**sink);
    if (!mac::Install("concurrent", "/game", 0, true, nullptr, &FlushBufferedLog) ||
        !mac::SetLogFile(name.c_str())) _exit(25);
    rex::log::Message message;
    message.level = rex::log::Level::kInfo;
    message.category = "test";
    message.text = "last buffered info line";
    message.time = std::chrono::system_clock::now();
    rex::GetLogger().Emit(message);
    struct stat before{};
    if (stat(name.c_str(), &before) || before.st_size != 0) _exit(38);
    std::thread first([] { raise(SIGABRT); });
    while (!flush_entered.load(std::memory_order_acquire)) usleep(1000);
    raise(SIGABRT);
    _exit(26);
  }
  if (concurrent < 0 || waitpid(concurrent, &status, 0) != concurrent ||
      !WIFEXITED(status) || WEXITSTATUS(status) != 128 + SIGABRT) return 27;
  std::ifstream concurrent_file(name);
  const std::string concurrent_log((std::istreambuf_iterator<char>(concurrent_file)), {});
  const auto info = concurrent_log.find("last buffered info line");
  const auto headline = concurrent_log.find("!!! ABORT DETECTED !!!");
  if (info == std::string::npos || headline == std::string::npos || info > headline ||
      concurrent_log.find("Executable: /game") == std::string::npos) return 28;
  if (argc > 1 && std::string_view(argv[1]) == "--concurrent-only") return 0;

  const auto start = std::chrono::steady_clock::now();
  const pid_t refault = fork();
  if (refault == 0) {
    InstallTestFallbacks();
    if (!mac::Install("refault", "/game", 0, true, &RefaultSameThread)) _exit(34);
    raise(SIGABRT);
    _exit(35);
  }
  if (refault < 0 || waitpid(refault, &status, 0) != refault || !WIFEXITED(status) ||
      WEXITSTATUS(status) != 128 + SIGBUS ||
      std::chrono::steady_clock::now() - start > std::chrono::seconds(2)) return 36;

  int chain_pipe[2];
  if (pipe(chain_pipe) != 0) return 39;
  const pid_t chained = fork();
  if (chained == 0) {
    close(chain_pipe[0]);
    chained_fd = chain_pipe[1];
    InstallTestFallbacks();
    if (!mac::Install("chain", "/game", 0, true, nullptr)) _exit(40);
    raise(SIGABRT);
    _exit(41);
  }
  close(chain_pipe[1]);
  char chain_byte = 0;
  const ssize_t chain_read = read(chain_pipe[0], &chain_byte, 1);
  close(chain_pipe[0]);
  if (chained < 0 || waitpid(chained, &status, 0) != chained || !WIFEXITED(status) ||
      WEXITSTATUS(status) != 128 + SIGABRT || chain_read != 1 || chain_byte != 1) return 42;

  // Player path: restore the default and let the original signal terminate.
  const int clear_player = open(name.c_str(), O_TRUNC | O_WRONLY);
  if (clear_player < 0) return 29;
  close(clear_player);
  const pid_t player = fork();
  if (player == 0) {
    // The parent forwards the stopped signal and verifies the termination status.
    if (ptrace(PT_TRACE_ME, 0, nullptr, 0) != 0) _exit(37);
    InstallTestFallbacks();
    if (!mac::Install("player", "/game", 0, false, nullptr) || !mac::SetLogFile(name.c_str())) _exit(30);
    raise(SIGABRT);
    _exit(31);
  }
  if (player < 0) return 32;
  for (;;) {
    if (waitpid(player, &status, 0) != player) return 32;
    if (!WIFSTOPPED(status)) break;
    if (ptrace(PT_CONTINUE, player, reinterpret_cast<caddr_t>(1), WSTOPSIG(status)) != 0) return 32;
  }
  if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGABRT) return 32;
  std::ifstream player_file(name);
  const std::string player_log((std::istreambuf_iterator<char>(player_file)), {});
  if (player_log.find("PC 0x") == std::string::npos ||
      player_log.find("PC 0x0000000000000000") != std::string::npos ||
      player_log.find("#00 0x") == std::string::npos) return 33;
  unlink(name.c_str());
  std::puts("PASS macOS crash format, concurrent faults, log flush, player signal and runtime handler chain");
}
