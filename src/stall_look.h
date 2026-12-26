#pragma once
//
// What the frame stall watchdog asks of the thread report (hang_report.h): when it looks and with which words.
//
// A frame that stops advancing leaves nothing in the log. The watchdog (render_phases.cpp) notes that the frame counter has not moved and, 6 s and 12 s into the stall, asks for a
// thread report. Two looks that agree say a thread is blocked; two that differ say the process is running, only not drawing. The report marks the thread that ticks the frame, so a
// reader sees where it is first. The look runs on a thread of its own: the watchdog's thread never waits for it.
//
// No OS and no SDK here: the rule and the words are checked in hang_report_test.cpp.

#include <cstdint>

#include "hang_report.h"

namespace larecomp::stalllook {

enum class Look : uint8_t { kNone, kFirst, kSecond };

// Seconds of a frame that does not move, at which the first and the second look are taken.
inline constexpr int kFirstLookSeconds = 6;
inline constexpr int kSecondLookSeconds = 12;

// Which look the watchdog takes when the frame has not moved for `stalled_seconds` (it counts once a second).
inline constexpr Look LookDue(int stalled_seconds) {
  if (stalled_seconds == kFirstLookSeconds) return Look::kFirst;
  if (stalled_seconds == kSecondLookSeconds) return Look::kSecond;
  return Look::kNone;
}

inline const char* ReasonOf(Look look) {
  switch (look) {
    case Look::kFirst: return "frame stalled, first look";
    case Look::kSecond: return "frame still stalled, second look";
    case Look::kNone: break;
  }
  return "";
}

// A look has more time than a close: nothing waits for it, and a report that ran out of time has no names. It still ends before the second look is due.
inline constexpr int64_t kLookBudgetMs = 5000;
inline constexpr int64_t kLookCaptureMs = 2000;
static_assert(kLookBudgetMs < (kSecondLookSeconds - kFirstLookSeconds) * 1000);

// The report's options for a look: the budgets above, the
// thread that ticks the frame marked (`frame_tid` 0: it is not known yet, nothing is marked) and the watchdog's own thread left running (`watcher_tid`).
inline hangreport::Options OptionsFor(Look look, uint32_t frame_tid, uint32_t watcher_tid) {
  hangreport::Options options;
  options.budget_ms = kLookBudgetMs;
  options.capture_ms = kLookCaptureMs;
  options.main_tid = frame_tid;
  options.watcher_tid = watcher_tid;
  options.words.reason = ReasonOf(look);
  options.words.main_tag = "FRAME";
  options.words.main_name = "frame thread";
  options.words.main_role = "ticks the frame";
  options.words.watchdog = "frame watchdog";
  return options;
}

}  // namespace larecomp::stalllook
