#pragma once
//
// A walk of a thread's stack from its saved registers with the modules' own unwind tables (RtlLookupFunctionEntry, RtlVirtualUnwind): no dbghelp and no lock, so it works while
// dbghelp is busy or while the thread is stopped and may hold a lock dbghelp wants. The thread report's capture (hang_report_os.cpp) and the crash report, when dbghelp is held
// by a symbol lookup that never returns (crash_handler.cpp), use it. Windows on x86-64 only; nowhere else there is anything to call.

#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))

#include <cstdint>

// windows.h defines the macros min and max unless NOMINMAX is set before it, and std::min and std::max stop compiling in a file that includes this header ahead of its own NOMINMAX.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "guarded_call.h"

namespace larecomp {

// Writes the instruction pointer of `context` and the return addresses above it into frames[0..n), at most `max`, and returns n. The first is the register as it is, the others
// are return addresses (the function that made the call holds the address before the return address, which is how each is looked up). A bad stack pointer faults on the read of
// a return address: the caller runs this under guarded::Call (guarded_call.h), and gives `count`, which is set to the number of frames written after each one, so that a fault
// leaves what was found before it. A first frame of zero (a call through a null pointer) is written and walked like any other: its return address is at the top of the stack.
inline int UnwindContext(CONTEXT context, uint64_t* frames, int max, int* count = nullptr) {
  int n = 0;
  if (count) *count = 0;
  while (n < max && (n == 0 || context.Rip)) {
    // After the first frame Rip is a return address: the function that made the call is the one that holds the address before it (a call that ends its function
    // would otherwise find the unwind data of the function behind it).
    const DWORD64 lookup = n == 0 ? context.Rip : context.Rip - 1;
    frames[n++] = context.Rip;
    if (count) *count = n;
    DWORD64 image_base = 0;
    PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(lookup, &image_base, nullptr);
    if (!function) {
      // A function with no unwind data is a leaf that has not moved the stack pointer: its return address is at the top of the stack (the x64 convention). Only the
      // first frame can be one; anywhere else the walk ends here.
      if (n != 1) break;
      context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
      context.Rsp += sizeof(DWORD64);
      continue;
    }
    PVOID handler_data = nullptr;
    DWORD64 establisher = 0;
    const DWORD64 previous_sp = context.Rsp;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, context.Rip, function, &context, &handler_data, &establisher, nullptr);
    if (context.Rsp <= previous_sp) break;  // the unwind data is wrong for this address: stop rather than spin
  }
  return n;
}

// UnwindContext under the fault guard, for a context that may hold a bad stack pointer (the crash report's own: the thread that crashed). Returns the frames written, those found
// before a fault or a throw included.
inline int UnwindContextGuarded(const CONTEXT& context, uint64_t* frames, int max) {
  struct Walk {
    const CONTEXT* context;
    uint64_t* frames;
    int max;
    int found;
  } walk{&context, frames, max, 0};
  guarded::Call(
      [](void* argument) {
        auto* w = static_cast<Walk*>(argument);
        UnwindContext(*w->context, w->frames, w->max, &w->found);
      },
      &walk);
  return walk.found;
}

}  // namespace larecomp

#endif
