#pragma once
//
// Who answers SIGABRT and std::terminate, and in what order.
//
// The crash logger puts its handlers on SIGABRT and on std::terminate when the app starts (crash_handler.cpp, InstallCrashLogger). The SDK puts
// its own there later, when the runtime starts, and replaces ours: it keeps ours only to give them back at shutdown and never calls them. An
// abort() (the SDK's "call to an invalid or unregistered function" ends in one) or an uncaught exception then wrote the SDK's report, whose
// frames have no function names. The SDK's handlers end in a message box when a window exists, and nothing after them runs until it is closed,
// so with the old order a player who leaves the box open can keep the process up and lose our named report.
//
// CrashChain puts our handlers on both again, after the runtime started, and keeps the ones they replaced. When the signal or the terminate
// call comes: our report is written and flushed, then the kept handler runs (once), then the process ends. Nothing here knows the game or the
// SDK, so a test program can run it. The Microsoft C runtime keeps the terminate handler per thread: it is put back on the thread that
// calls TakeBack, which started the runtime, so the terminate take-back covers the process's main thread only: an uncaught throw on a guest
// or worker thread ends in abort() and gets the abort report, without the exception's text. A signal handler is the process's.
#include <atomic>
#include <csignal>
#include <exception>

namespace larecomp::crash {

using SignalHandler = void (*)(int);
using TerminateHandler = void (*)();

// Puts `ours` on SIGABRT. Returns the handler that was there when it is a function to call, and nullptr when there was none (the default
// action or "ignore"), when the signal could not be set, or when `ours` was there already (so a second call never loses the first one's answer).
inline SignalHandler TakeAbortSignal(SignalHandler ours) {
    const SignalHandler previous = std::signal(SIGABRT, ours);
    if (previous == SIG_ERR || previous == SIG_DFL || previous == SIG_IGN || previous == ours) return nullptr;
    return previous;
}

// The two steps of a crash that are ours. They are different types, so that a call that gives them in the wrong order does not compile.
template <typename F> struct ReportStep { F run; };  // writes our report and flushes it
template <typename F> struct EndStep { F run; };     // ends the process
template <typename F> ReportStep(F) -> ReportStep<F>;
template <typename F> EndStep(F) -> EndStep<F>;

class CrashChain {
public:
    // Puts our handlers on SIGABRT and on std::terminate, and keeps the ones they replaced. Taken again, the first answers are kept.
    void TakeBack(SignalHandler ours_signal, TerminateHandler ours_terminate) {
        if (const SignalHandler previous = TakeAbortSignal(ours_signal)) signal_.store(previous);
        const TerminateHandler previous = std::set_terminate(ours_terminate);
        if (previous && previous != ours_terminate) terminate_.store(previous);
    }

    // An abort: the report, the kept SIGABRT handler (once), the end.
    template <typename R, typename E>
    void RunAbort(int signal, ReportStep<R> report, EndStep<E> end) {
        report.run();
        if (const SignalHandler kept = signal_.exchange(nullptr)) kept(signal);
        end.run();
    }

    // An uncaught exception: the report, the kept terminate handler (once), the end.
    template <typename R, typename E>
    void RunTerminate(ReportStep<R> report, EndStep<E> end) {
        report.run();
        if (const TerminateHandler kept = terminate_.exchange(nullptr)) kept();
        end.run();
    }

private:
    std::atomic<SignalHandler> signal_{nullptr};
    std::atomic<TerminateHandler> terminate_{nullptr};
};

}  // namespace larecomp::crash
