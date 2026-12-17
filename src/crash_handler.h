#pragma once

void InstallCrashLogger();
void ConfigureWindowlessCrashPolicy(bool windowless);
bool CrashDialogSuppressed();

// Logs "Process exiting normally (exit/return from main)" and flushes the log, once. The C runtime's atexit calls it for a return from main; the
// fast exit (exit_fast.h) calls it itself, because it ends the process before any atexit handler runs. Registered by InstallCrashLogger.
void NoteProcessExiting();

// Logs where every thread of the process is, one stack each (Windows; no-op elsewhere), for a freeze that leaves nothing else in
// the log. Each thread is stopped for the few microseconds a copy of its context and stack takes (no allocation, no log call
// while it is stopped) and walked afterwards from that copy, so it cannot deadlock on a lock the stopped thread held.
void LogAllThreadStacks(const char* reason);

// The second half of the crash logger, for after TitleRuntime::Load made the guest memory (call it from OnTitleLaunch,
// never earlier: on Linux it refuses to install while g_guest_mem is not set).
// Linux: the runtime puts its own SIGSEGV and SIGILL handling in place while Load makes the guest memory, and the crash logger
// has to sit behind it for the faults it handles and in front of it for the rest (the long note in
// crash_handler.cpp). Windows has nothing to put in place (the unhandled exception filter is that place); it arms the hidden
// crash test (mcla_test_crash) here.
void InstallCrashLoggerAfterRuntime();
#if defined(_WIN32)
inline void NoteCrashLogFile() {}
#else
// Linux: tells the crash reports which file the SDK's log sink writes (call it from OnInit, once the SDK has opened it).
void NoteCrashLogFile();
#endif
