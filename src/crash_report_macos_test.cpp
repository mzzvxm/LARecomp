#include "crash_report_macos.h"
#include <rex/platform/exception_handler.h>
#include <rex/platform/process.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

namespace {
void FallbackExit(int sig) { _exit(200 + sig); }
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

int main() {
  using namespace larecomp::crash;
  mac::Report r;
  r.signal = SIGSEGV; r.pc = 0x1234; r.address = 0x20; r.tid = 42; r.pid = 50;
  r.seconds = 0; r.build = "build-id"; r.executable = "/game/app";
  r.frames[0] = 0x1000; r.frames[1] = 0x2000; r.frame_count = 2;
  char storage[4096]; Text text(storage, sizeof(storage)); mac::Format(text, r);
  const std::string formatted(text.data(), text.size());
  for (const std::string_view expected : {
           "[1970-01-01 00:00:00.000] [error] [larecomp.crash] [t42] !!! CRASH DETECTED !!!",
           "Build: build-id", "Title memory (sampled): unavailable", "Codigo: 0x0000000B",
           "Access violation: ? em 0x0000000000000020", "Faulting instruction:",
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
  unlink(name.c_str());
  std::puts("PASS macOS crash format, fatal signal, and runtime handler chain");
}
