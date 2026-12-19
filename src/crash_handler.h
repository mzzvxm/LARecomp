#pragma once

void InstallCrashLogger();
void ConfigureWindowlessCrashPolicy(bool windowless);
bool CrashDialogSuppressed();

// Logs "Process exiting normally (exit/return from main)" and flushes the log, once. The C runtime's atexit calls it for a return from main; the
// fast exit (exit_fast.h) calls it itself, because it ends the process before any atexit handler runs. Registered by InstallCrashLogger.
void NoteProcessExiting();

// The second half of the crash logger, for after TitleRuntime::Load made the guest memory (call it from OnTitleLaunch,
// never earlier: on Linux it refuses to install while g_guest_mem is not set).
// Linux: the runtime puts its own SIGSEGV and SIGILL handling in place while Load makes the guest memory, and the crash logger
// has to sit behind it for the faults it handles and in front of it for the rest (the long note in
// crash_handler.cpp). Windows has nothing to put in place (the unhandled exception filter is that place); it arms the hidden
// crash test (mcla_test_crash) here.
void InstallCrashLoggerAfterRuntime();
#if defined(_WIN32)
inline void NoteCrashLogFile() {}
// Windows: puts the crash logger's SIGABRT and terminate handlers back over the runtime's (crash_abort_chain.h). Call it from
// LarecompApp::GetCrashOptions, which the runtime calls inside rex::Init, after it put its handlers in place and before any driver loads.
void TakeBackCrashHandlers();
// mcla_test_crash=abort-guest (Windows only): a worker thread cannot make a guest thread abort, so it only asks, and a hook that runs on the main
// guest thread each frame calls this. True once, after the test asked: the hook then makes a call to a guest address no function holds, as the
// game's own bad indirect call does, and the report is written on a guest thread.
bool CrashTestGuestAbortDue();
#else
inline bool CrashTestGuestAbortDue() { return false; }
inline void TakeBackCrashHandlers() {}  // Linux and macOS install their handlers in the right order already
// Linux: tells the crash reports which file the SDK's log sink writes (call it from OnInit, once the SDK has opened it).
void NoteCrashLogFile();
#endif
