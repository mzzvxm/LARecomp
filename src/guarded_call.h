#pragma once
//
// A call that cannot take the process down with it: a C++ exception that comes out of it is caught, and where the build has structured exceptions (Windows with the
// Microsoft compiler, or with Clang when it takes __try, MinGW's included) so is a fault (an access violation in a stack unwind, a divide by zero). The close watchdog (exit_fast.h) and the thread report
// (hang_report.h) run code on a process that is already hung and that is about to be ended with code 124; a fault in that code must end the call, not the process
// with a crash code.
//
// Not contained: a stack overflow, and a fault in a build whose compiler has no __try (MinGW with GCC): there the call is only wrapped in try/catch.
// The MinGW build of this game is Clang with -fms-extensions (CMakeLists.txt sets it: mc_engine/camera/camera_look.cpp has a __try too), so it has structured exceptions like
// the Microsoft one. kContainsFaults says which one this build has, so a test that plants a fault can say it was skipped.

// 1 when this build can hold a __try: Windows with the Microsoft runtime, or with Clang when it takes __try (-fms-extensions).
#if defined(_WIN32) && !defined(__MINGW32__)
#define LARECOMP_GUARDED_SEH 1
#elif defined(_WIN32) && defined(__clang__)
#if !__is_identifier(__try)
#define LARECOMP_GUARDED_SEH 1
#endif
#endif

namespace larecomp::guarded {

#if defined(LARECOMP_GUARDED_SEH)
inline constexpr bool kContainsFaults = true;
#else
inline constexpr bool kContainsFaults = false;
#endif

using Fn = void (*)(void*);

namespace detail {
#if defined(LARECOMP_GUARDED_SEH)
#if defined(__MINGW32__)
// Keep the C++ handler closer to the throw than the SEH handler. Unwinding
// a C++ cleanup through __except can abort in LLVM-MinGW's libc++abi.
__attribute__((noinline)) inline bool CallWithCppHandler(Fn fn, void* arg) noexcept {
  try {
    fn(arg);
    return true;
  } catch (...) {
    return false;
  }
}
#endif

// Only the __try in this function (a function that has C++ objects to unwind cannot hold one), and never inlined into a caller that does.
__attribute__((noinline)) inline bool CallWithFaultHandler(Fn fn, void* arg) {
  __try {
#if defined(__MINGW32__)
    return CallWithCppHandler(fn, arg);
#else
    fn(arg);
    return true;
#endif
  } __except (1) {  // EXCEPTION_EXECUTE_HANDLER
    return false;
  }
}
#endif
}  // namespace detail

// Runs fn(arg). False: it threw or faulted (what it did before that stays done).
inline bool Call(Fn fn, void* arg) noexcept {
  try {
#if defined(LARECOMP_GUARDED_SEH)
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
