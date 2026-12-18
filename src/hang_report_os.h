#pragma once
//
// The thread report's operating system side (hang_report.h has the report and the rules): the Windows, Linux and "no report" versions of Ops, and the
// one call the close watchdog and the frame stall watchdog make.

#include <cstdint>

#include "hang_report.h"

namespace larecomp::hangreport {

// The operating system's id of the calling thread, the id the report lists (GetCurrentThreadId; gettid on Linux; 0 where there is no report).
uint32_t CurrentThreadId();

// This platform's Ops. Made once and never destroyed (a symbol worker may still use it while the process ends).
Ops& PlatformOps();

// Runs the report on this process through PlatformOps, on the process' one Report (made the first time, never freed, reset by each run; one run at a time: a run that starts
// while an earlier one or its threads are busy writes one line saying so and does nothing else). May allocate and lock before the first suspend, so it runs on a thread of its
// own: the close watchdog's helper (exit_fast.h EndAfterHang's `before`), or the frame stall watchdog's look, never on a watcher. `ops` (the tests' fake; null: PlatformOps) is
// what the report and RescueSuspendedThread then use.
void RunInThisProcess(const Options& options, Sink& sink, Ops* ops = nullptr);

// The close watchdog's `rescue` (exit_fast.h EndAfterHang): when the report has not finished in its time, lets go of the thread it has suspended, if any, once, and says what it
// did. Safe to call whether or not a report ever started (nothing suspended). The report lets its own thread go when its capture overruns (hang_report.h), so this is the
// second line of defence for the close.
RescueResult RescueSuspendedThread();

}  // namespace larecomp::hangreport
