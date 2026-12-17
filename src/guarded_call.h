#pragma once
//
// A call that cannot take the process down with it: a C++ exception that comes out of it is caught, and where the platform has structured exceptions (Windows, built
// for the Microsoft runtime) so is a fault (an access violation in a stack unwind, a divide by zero). The close watchdog (exit_fast.h) and the thread report
// (hang_report.h) run code on a process that is already hung and that is about to be ended with code 124; a fault in that code must end the call, not the process
// with a crash code.
//
// Not contained: a stack overflow, and on a MinGW build (its compiler has no __try) a fault: there the call is only wrapped in try/catch.
// kContainsFaults says which one this build has, so a test that plants a fault can say it was skipped.

namespace larecomp::guarded {

#if defined(_WIN32) && !defined(__MINGW32__)
inline constexpr bool kContainsFaults = true;
#else
inline constexpr bool kContainsFaults = false;
#endif

using Fn = void (*)(void*);

namespace detail {
#if defined(_WIN32) && !defined(__MINGW32__)
// Only the __try in this function (a function that has C++ objects to unwind cannot hold one), and never inlined into a caller that does.
__attribute__((noinline)) inline bool CallWithFaultHandler(Fn fn, void* arg) {
  __try {
    fn(arg);
    return true;
  } __except (1) {  // EXCEPTION_EXECUTE_HANDLER
    return false;
  }
}
#endif
}  // namespace detail

// Runs fn(arg). False: it threw or faulted (what it did before that stays done).
inline bool Call(Fn fn, void* arg) noexcept {
  try {
#if defined(_WIN32) && !defined(__MINGW32__)
    return detail::CallWithFaultHandler(fn, arg);
#else
    fn(arg);
    return true;
#endif
  } catch (...) {
    return false;
  }
}

}  // namespace larecomp::guarded
