#pragma once
// What the game's own fatal-error routine said, kept for the crash report.
//
// RAGE's fatal routine (sub_821BD618) calls the handler it has been given, if any, and then spins forever. The recompiled
// build cannot spin: the optimiser drops the empty loop, so what follows the call is whatever the compiler puts after code it
// takes for unreachable. On Windows that is a breakpoint (0x80000003 at the end of rex_sub_821BD618), and the SDK writes its
// report and shows its box. The hook at the routine's entry (diagnostics.cpp, MCLA_RageFatal) logs the message when the fatal
// is called, but by the time the crash block is written that line is far above it: the SDK's report is about seventy lines, and
// other threads go on logging while the box is open. A report that holds only the end of the log (the launcher's copy of it is
// the last thirty lines) then shows a breakpoint and no reason. This keeps the first fatal in a fixed buffer so the crash block
// can say it again.
//
// Everything here may run inside a crash handler: no heap, no locks, no libc beyond the compiler's builtins. The test is
// src/rage_fatal_note_test.cpp.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "crash_report_util.h"

namespace larecomp::rage_fatal {

// The allocator's message when it is handed a pointer none of its own heaps owns ("sysMemMultiAllocator::Free(%p) - ...",
// and the same for Resize). r4 is that pointer.
inline bool IsUnownedPointerMessage(std::string_view format) {
  constexpr std::string_view kFree = "sysMemMultiAllocator::Free(";
  constexpr std::string_view kResize = "sysMemMultiAllocator::Resize(";
  constexpr std::string_view kReason = "Not owned by any known heap";
  const bool allocator = format.substr(0, kFree.size()) == kFree || format.substr(0, kResize.size()) == kResize;
  return allocator && format.find(kReason) != std::string_view::npos;
}

// How a pointer the game's allocator does not own reads. These are readings of the value, not causes: the report's reader
// still has to find out what the pointer was.
inline constexpr std::string_view kReadsAsNull = "looks like a null pointer plus an offset: it is in the first 64 KiB";
inline constexpr std::string_view kReadsAsResource =
    "is in 0x50000000-0x6FFFFFFF, the range resource files are built for; the guest heap also uses that range, so the "
    "value alone does not say which it is";
inline constexpr std::string_view kReadsAsText = "looks like four text characters, as if text was written over a pointer";
inline constexpr std::string_view kReadsAsNothing = "is in no range that says more about it";

inline std::string_view DescribeUnownedPointer(uint32_t pointer) {
  if (pointer < 0x10000) return kReadsAsNull;
  // Resource files are built for 0x50000000 (virtual) and 0x60000000 (physical); the loader moves every pointer it knows
  // about to where the chunk landed, so one it did not move still has its built-for value. The guest's own heap lives in
  // the same range.
  if (pointer >= 0x50000000u && pointer < 0x70000000u) return kReadsAsResource;
  bool text = true;
  for (int shift = 0; shift < 32; shift += 8) {
    const uint32_t byte = (pointer >> shift) & 0xFF;
    if (byte < 0x20 || byte > 0x7E) text = false;
  }
  if (text) return kReadsAsText;
  return kReadsAsNothing;
}

// The pieces of the line, so the longest one can be worked out at compile time.
inline constexpr std::string_view kLead = "Game fatal: ";
inline constexpr std::string_view kUnreadable = "<unreadable>";
inline constexpr std::string_view kR4 = " | r4=0x";
inline constexpr std::string_view kR5 = " r5=0x";
inline constexpr std::string_view kR6 = " r6=0x";
inline constexpr std::string_view kFirstArgument = " | text arguments: '";
inline constexpr std::string_view kNextArgument = " '";
inline constexpr std::string_view kPointerLead = " | no heap of the game's allocator owns the pointer; it ";
inline constexpr std::string_view kMoreLead = " | ";
inline constexpr std::string_view kMoreTail = " more fatal(s) were called after it";

inline constexpr size_t kFormatBytes = 160;  // with the terminating NUL
inline constexpr size_t kArgBytes = 64;

constexpr size_t LongestReading() {
  size_t longest = 0;
  for (const std::string_view reading : {kReadsAsNull, kReadsAsResource, kReadsAsText, kReadsAsNothing}) {
    if (reading.size() > longest) longest = reading.size();
  }
  return longest;
}

// The longest line Append can write: every text at its limit, the allocator's reading, and a ten-digit count of later fatals.
inline constexpr size_t kMaxLineBytes = kLead.size() + (kFormatBytes - 1) + kR4.size() + 8 + kR5.size() + 8 + kR6.size() + 8 +
                                        kFirstArgument.size() + (kArgBytes - 1) + 1 +
                                        2 * (kNextArgument.size() + (kArgBytes - 1) + 1) + kPointerLead.size() +
                                        LongestReading() + kMoreLead.size() + 10 + kMoreTail.size();

// What each crash report gives Append to fill (crash_handler.cpp, crash_report_macos.h); the Linux report's body buffer is
// larger (crash_report_linux.h checks it).
inline constexpr size_t kLineBufferBytes = 768;
static_assert(kMaxLineBytes <= kLineBufferBytes, "the longest fatal line must fit the buffers the crash reports use");

class Note {
 public:
  // One call per fatal, from the hook. Only the first is kept (it is the one that ends its thread); the rest are counted.
  void Record(std::string_view format, std::string_view arg1, std::string_view arg2, std::string_view arg3,
              uint32_t r4, uint32_t r5, uint32_t r6) {
    count_.fetch_add(1, std::memory_order_relaxed);
    uint32_t expected = kEmpty;
    if (!state_.compare_exchange_strong(expected, kWriting, std::memory_order_acq_rel)) return;
    CopyText(format_, kFormatBytes, format);
    CopyText(arg_[0], kArgBytes, arg1);
    CopyText(arg_[1], kArgBytes, arg2);
    CopyText(arg_[2], kArgBytes, arg3);
    r_[0] = r4;
    r_[1] = r5;
    r_[2] = r6;
    state_.store(kKept, std::memory_order_release);
  }

  // "Game fatal: <message> | r4=0x........ r5=0x........ r6=0x........ | ...". False, and nothing appended, when the game
  // has not called its fatal routine.
  bool Append(crash::Text& text) const {
    if (state_.load(std::memory_order_acquire) != kKept) return false;
    Put(text, kLead);
    if (format_[0]) {
      text.Str(format_);
    } else {
      Put(text, kUnreadable);
    }
    Put(text, kR4);
    text.Hex(r_[0], 8);
    Put(text, kR5);
    text.Hex(r_[1], 8);
    Put(text, kR6);
    text.Hex(r_[2], 8);
    bool first = true;
    for (const auto& arg : arg_) {
      if (!arg[0]) continue;
      Put(text, first ? kFirstArgument : kNextArgument);
      text.Str(arg);
      text.Char('\'');
      first = false;
    }
    if (IsUnownedPointerMessage(format_)) {
      Put(text, kPointerLead);
      Put(text, DescribeUnownedPointer(r_[0]));
    }
    const uint32_t count = count_.load(std::memory_order_relaxed);
    if (count > 1) {
      Put(text, kMoreLead);
      text.Dec(count - 1);
      Put(text, kMoreTail);
    }
    return true;
  }

  uint32_t Count() const { return count_.load(std::memory_order_relaxed); }

 private:
  static constexpr uint32_t kEmpty = 0;
  static constexpr uint32_t kWriting = 1;
  static constexpr uint32_t kKept = 2;

  static void Put(crash::Text& text, std::string_view piece) { text.Chars(piece.data(), piece.size()); }

  // Printable ASCII only, cut at the buffer, always terminated: the text came out of guest memory and the report must not
  // trust it.
  static void CopyText(char* out, size_t capacity, std::string_view text) {
    size_t n = 0;
    for (const char c : text) {
      if (n + 1 >= capacity || c == '\0') break;
      const auto byte = static_cast<unsigned char>(c);
      out[n++] = (byte < 0x20 || byte > 0x7E) ? '?' : c;
    }
    out[n] = '\0';
  }

  static_assert(std::atomic<uint32_t>::is_always_lock_free);
  std::atomic<uint32_t> state_{kEmpty};
  std::atomic<uint32_t> count_{0};
  uint32_t r_[3]{};
  char format_[kFormatBytes]{};
  char arg_[3][kArgBytes]{};
};

// The one the hook writes and the crash reports read.
inline constinit Note latest;

// Ends the thread on a trap where the recompiled routine would otherwise run on.
//
// What follows the routine's last call is whatever the compiler leaves after code it takes for unreachable. On x86-64
// Windows that is a breakpoint (int3), which the crash report names by address and code, so nothing is done there: the
// routine ends as it always did. On x86-64 Linux the compiler leaves no instruction at all: once the handler has returned,
// the thread runs on through the routine's alignment padding into the next function's prologue with whatever the registers
// hold, and can do damage (a save written from garbage state) before anything crashes. The hook therefore ends the thread
// itself, after it has logged and recorded the fatal, with a trap that the Linux and macOS reports handle (SIGTRAP) and that
// every host ends in the same way.
inline void EndHere() {
#if !defined(_WIN32)
  __builtin_debugtrap();
#endif
}

// Calls EndHere when the hook returns, by whichever path.
class EndAtScopeExit {
 public:
  EndAtScopeExit() = default;
  EndAtScopeExit(const EndAtScopeExit&) = delete;
  EndAtScopeExit& operator=(const EndAtScopeExit&) = delete;
  ~EndAtScopeExit() { EndHere(); }
};

}  // namespace larecomp::rage_fatal
