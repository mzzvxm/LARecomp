// A check that needs no game: who answers SIGABRT and std::terminate, and in what order, after the runtime has put its own handlers over the crash
// logger's (crash_abort_chain.h). It runs the CrashChain the crash logger uses, with a fake report and end.
// Build: cmake --build <build dir> --target larecomp_crash_abort_chain_test, then run it; exit 0 = passed.
//
// The fake end only records. The Microsoft C runtime puts the default action back before it runs a signal handler and glibc does not: the check
// sets the handler again before each raise, so it means the same on both.

#include <csignal>
#include <cstdio>
#include <exception>
#include <string>

#include "crash_abort_chain.h"

using larecomp::crash::CrashChain;
using larecomp::crash::EndStep;
using larecomp::crash::ReportStep;
using larecomp::crash::SignalHandler;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failed;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

CrashChain g_chain;
std::string g_calls;        // R = our report, r = the runtime's signal handler, t = the runtime's terminate handler, E = the end
int g_runtime_signal = 0;   // the signal number the runtime's handler was given

void RuntimeHandler(int signal) {
    g_calls += 'r';
    g_runtime_signal = signal;
}
void RuntimeTerminate() { g_calls += 't'; }
void NoTerminate() {}

// Our handlers: the chain with a fake report and a fake end.
void LoggerHandler(int signal) {
    g_chain.RunAbort(signal, ReportStep{[] { g_calls += 'R'; }}, EndStep{[] { g_calls += 'E'; }});
}
void LoggerTerminate() {
    g_chain.RunTerminate(ReportStep{[] { g_calls += 'R'; }}, EndStep{[] { g_calls += 'E'; }});
}

void TakeBack() { g_chain.TakeBack(&LoggerHandler, &LoggerTerminate); }

void Reset() {
    std::signal(SIGABRT, SIG_DFL);
    std::set_terminate(&NoTerminate);
    g_chain.RunAbort(0, ReportStep{[] {}}, EndStep{[] {}});  // drops the handlers kept by an earlier case
    g_chain.RunTerminate(ReportStep{[] {}}, EndStep{[] {}});
    g_calls.clear();
    g_runtime_signal = 0;
}

// Raises SIGABRT with `handler` on it, and returns the calls it made.
std::string Raise(SignalHandler handler) {
    g_calls.clear();
    std::signal(SIGABRT, handler);
    std::raise(SIGABRT);
    return g_calls;
}

// Calls the terminate handler that is set, as std::terminate does, and returns the calls it made.
std::string Terminate() {
    g_calls.clear();
    std::get_terminate()();
    return g_calls;
}

}  // namespace

int main() {
    // Nothing on the signal before: no runtime handler to run, our report and the end only.
    Reset();
    TakeBack();
    CHECK(Raise(&LoggerHandler) == "RE");

    // The runtime's handler over ours, as rex::Init puts it: its report alone, none of ours. Taking the signal back keeps the runtime's
    // handler, and an abort writes our report first, then the runtime's, then ends.
    Reset();
    TakeBack();                                                      // the app's start
    CHECK(std::signal(SIGABRT, &RuntimeHandler) == &LoggerHandler);  // the runtime's start
    CHECK(Raise(&RuntimeHandler) == "r");
    std::signal(SIGABRT, &RuntimeHandler);
    TakeBack();                                                      // after the runtime started
    CHECK(Raise(&LoggerHandler) == "RrE");
    CHECK(g_runtime_signal == SIGABRT);

    CHECK(Raise(&LoggerHandler) == "RE");  // the runtime's handler runs once

    // "Ignore" on the signal: nothing to run before the end.
    Reset();
    std::signal(SIGABRT, SIG_IGN);
    TakeBack();
    CHECK(Raise(&LoggerHandler) == "RE");

    // The terminate handler, the same three steps: the runtime's handler over ours answers alone until ours is taken back.
    Reset();
    std::set_terminate(&LoggerTerminate);                              // the app's start
    CHECK(std::set_terminate(&RuntimeTerminate) == &LoggerTerminate);  // the runtime's start
    CHECK(Terminate() == "t");
    TakeBack();  // after the runtime started
    CHECK(Terminate() == "RtE");
    CHECK(Terminate() == "RE");  // the runtime's handler runs once

    // Both over ours, and taken twice: the first answers are kept, and the two kept handlers do not mix.
    Reset();
    std::signal(SIGABRT, &RuntimeHandler);
    std::set_terminate(&RuntimeTerminate);
    TakeBack();
    TakeBack();
    CHECK(Terminate() == "RtE");
    CHECK(Raise(&LoggerHandler) == "RrE");

    Reset();
    if (g_failed) {
        std::printf("%d of %d checks failed\n", g_failed, g_checks);
        return 1;
    }
    std::printf("crash_abort_chain_test: %d checks passed\n", g_checks);
    return 0;
}
