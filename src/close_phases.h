#pragma once
//
// The steps of a close, in the order they run, named so that a hung close says where it stopped (close_watchdog.h's report, larecomp_app.cpp).
//
// WHY. The close watchdog used to know three or four places (OnShutdown's steps and FinishProcess), all after the SDK's stop of the title, so a hang
// before them was always "before app shutdown", and nothing said which step it was in. The game can set a phase only where the SDK calls it: the end of
// OnRun, OnStop (the SDK's frame-loop and title unload), OnTitleUnload (between the title's threads stopping and the systems detaching), OnShutdown (each of its
// steps) and OnRelease, then FinishProcess. What the SDK does between OnStop's entry and OnTitleUnload (the terminate notifications, the guest threads' stop, the
// title's threads' stop) and between OnTitleUnload and OnStop's return (the systems' detach and destroy) has no callback: the phase line says so (Info::inside)
// instead of guessing.
//
// The phases only move forward: a path that runs a step twice or out of order (StopBeforeTitleEnds runs from OnRun's end and again from OnShutdown, a
// batch action never runs OnRun) never makes the report say the close went back. A phase is also set only during a close: a title unload that is not one
// (the in-process restart, a failed launch) leaves them alone (larecomp_app.cpp OnTitleUnload). No SDK in this header: close_phases_test.cpp checks the order, the
// names and the keys.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace larecomp::closephase {

enum class Phase : uint8_t {
  kArmed,             // the close work is done and the watchdog is armed
  kRendererStop,      // StopBeforeTitleEnds: the renderer's stop
  kRunEnded,          // the end of OnRun: Run returned, the SDK's Shutdown follows
  kStopEntered,       // OnStop: the SDK ends the frame loop and unloads the title
  kTitleUnload,       // OnTitleUnload: the title's threads have stopped
  kStopReturned,      // OnStop returned: the title is unloaded
  kShutdownListener,  // OnShutdown: the UI listener and the SDK references
  kShutdownBuilds,    // OnShutdown: the boot and city pack builds
  kShutdownDiscord,   // OnShutdown: Discord and the profiler
  kShutdownTimer,     // OnShutdown: the high-resolution timer
  kShutdownSettings,  // OnShutdown: the settings' unregistration
  kShutdownLog,       // OnShutdown: the log's flush and close
  kShutdownDone,      // OnShutdown returned
  kReleaseEntered,    // OnRelease
  kReleased,          // OnRelease returned: the SDK unregisters the settings and stops its systems
  kFinishFlush,       // FinishProcess: the flush hooks
  kFinishExit,        // FinishProcess: the exit
  kCount
};

struct Info {
  Phase phase;
  const char* key;     // the value of the hidden setting that blocks the close here (tests and proofs)
  const char* name;    // what the log line says
  const char* inside;  // what runs while the close is in this phase: where a hang here can be
};

inline constexpr Info kTable[] = {
    {Phase::kArmed, "armed", "the close work is done and the watchdog is armed",
     "the renderer's stop, then the end of OnRun"},
    {Phase::kRendererStop, "renderer_stop", "StopBeforeTitleEnds: the renderer's stop",
     "the renderer's shutdown (its own stage is in the line above)"},
    {Phase::kRunEnded, "run_ended", "the end of OnRun: the SDK's Shutdown follows",
     "the SDK's Shutdown before OnStop (the UI's BeginStop), which the game cannot see"},
    {Phase::kStopEntered, "stop", "OnStop: the SDK ends the frame loop and unloads the title",
     "TitleApp::OnStop: the terminate notifications, the guest threads' stop and the title's threads' stop; these SDK steps have no callback, so a hang "
     "before OnTitleUnload is somewhere in them"},
    {Phase::kTitleUnload, "title_unload", "OnTitleUnload: the title's threads have stopped",
     "the SDK's detach of its systems and the freeing of guest memory, which have no callback"},
    {Phase::kStopReturned, "stop_returned", "OnStop returned: the title is unloaded",
     "the SDK between OnStop and OnShutdown"},
    {Phase::kShutdownListener, "shutdown_listener", "OnShutdown: the UI listener and the SDK references",
     "the first lines of OnShutdown and, when OnRun never ran (a failed setup, a batch action), the renderer's stop, which then runs in this step"},
    {Phase::kShutdownBuilds, "shutdown_builds", "OnShutdown: the boot and city pack builds",
     "the wait for a boot build and the stop of a background city pack build"},
    {Phase::kShutdownDiscord, "shutdown_discord", "OnShutdown: Discord and the profiler",
     "Discord's shutdown, the profiler's shutdown"},
    {Phase::kShutdownTimer, "shutdown_timer", "OnShutdown: the high-resolution timer",
     "the timer's release"},
    {Phase::kShutdownSettings, "shutdown_settings", "OnShutdown: the settings' unregistration",
     "the settings' unregistration"},
    {Phase::kShutdownLog, "shutdown_log", "OnShutdown: the log's flush and close",
     "the log's flush and close"},
    {Phase::kShutdownDone, "shutdown_done", "OnShutdown returned",
     "the SDK between OnShutdown and OnRelease"},
    {Phase::kReleaseEntered, "release", "OnRelease",
     "TitleApp::OnRelease (COM)"},
    {Phase::kReleased, "released", "OnRelease returned: the SDK stops its systems",
     "the SDK's settings unregistration, rex::Stop (the drivers' and systems' stop) and its final teardown, which have no callback"},
    {Phase::kFinishFlush, "finish_flush", "FinishProcess: the flush hooks",
     "the flush hooks"},
    {Phase::kFinishExit, "finish_exit", "FinishProcess: the exit",
     "the log's note, the C streams' flush and the process end"},
};

inline constexpr size_t kPhaseCount = static_cast<size_t>(Phase::kCount);
static_assert(sizeof(kTable) / sizeof(kTable[0]) == kPhaseCount, "one row per phase");

inline constexpr const Info& Describe(Phase phase) { return kTable[static_cast<size_t>(phase)]; }
inline constexpr const char* Name(Phase phase) { return Describe(phase).name; }

// The phase a hidden setting's value names, or false. "armed" is the start of the close: nothing runs before it that could be blocked, so it is no
// value.
inline bool FromKey(std::string_view key, Phase* out) {
  for (const Info& row : kTable) {
    if (row.phase == Phase::kArmed) continue;
    if (key == row.key) {
      if (out) *out = row.phase;
      return true;
    }
  }
  return false;
}

namespace detail {
// Plain atomics: no destructor, so a straggler thread reading them while the process ends meets nothing destroyed (settings/immortal.h).
inline std::atomic<uint8_t> g_current{static_cast<uint8_t>(Phase::kArmed)};
inline std::atomic<uint8_t> g_block_at{static_cast<uint8_t>(Phase::kCount)};  // kCount: nowhere
}  // namespace detail

inline Phase Current() { return static_cast<Phase>(detail::g_current.load(std::memory_order_acquire)); }

// The step where the close is made to stop on purpose (the hidden setting; the proof that the hang report names a blocked step). kCount: nowhere.
inline void BlockAt(Phase phase) { detail::g_block_at.store(static_cast<uint8_t>(phase), std::memory_order_release); }
inline Phase BlockedAt() { return static_cast<Phase>(detail::g_block_at.load(std::memory_order_acquire)); }

// The close reached `phase`. Moves the current phase forward only (false: it was already there or past it). When `phase` is the step to block at, `block`
// runs once on the calling thread (it does not return in the proof; nothing else calls it).
inline bool Enter(Phase phase, void (*block)(Phase) = nullptr) {
  uint8_t now = detail::g_current.load(std::memory_order_acquire);
  bool moved = false;
  while (now < static_cast<uint8_t>(phase)) {
    if (detail::g_current.compare_exchange_weak(now, static_cast<uint8_t>(phase), std::memory_order_acq_rel)) {
      moved = true;
      break;
    }
  }
  if (moved && block) {
    uint8_t target = static_cast<uint8_t>(phase);
    if (detail::g_block_at.compare_exchange_strong(target, static_cast<uint8_t>(Phase::kCount), std::memory_order_acq_rel)) block(phase);
  }
  return moved;
}

// The SDK unloaded the title. That is a step of a close only once the close has entered OnStop: the in-process restart (the "Title exited" prompt) and a failed
// launch unload a title too, and a phase that only moves forward would then leave the next real close's steps 2 to 4 unnamed (and a blocked step among them
// unreached). False: not during a close (nothing moved) or already there.
inline bool EnterTitleUnload(void (*block)(Phase) = nullptr) {
  if (Current() < Phase::kStopEntered) return false;
  return Enter(Phase::kTitleUnload, block);
}

// Test only: back to the start.
inline void ResetForTest() {
  detail::g_current.store(static_cast<uint8_t>(Phase::kArmed), std::memory_order_release);
  detail::g_block_at.store(static_cast<uint8_t>(Phase::kCount), std::memory_order_release);
}

}  // namespace larecomp::closephase
