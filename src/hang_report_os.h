#pragma once
//
// The thread report's operating system side (hang_report.h has the report and the rules): the Windows, Linux and "no report" versions of Ops, and the
// one call the close watchdog makes.

#include <cstdint>

#include "hang_report.h"

namespace larecomp::hangreport {

// The operating system's id of the calling thread, the id the report lists (GetCurrentThreadId; gettid on Linux; 0 where there is no report).
uint32_t CurrentThreadId();

// This platform's Ops. Made once and never destroyed (a symbol worker may still use it while the process ends).
Ops& PlatformOps();

// Runs the report on this process through PlatformOps, with a report that is made now and never freed. May allocate and lock before the first suspend, so it
// runs on the close watchdog's helper thread (exit_fast.h EndAfterHang's `before`), never on the watcher.
void RunInThisProcess(const Options& options, Sink& sink);

}  // namespace larecomp::hangreport
