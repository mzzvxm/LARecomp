// Check of the steps of a close (close_phases.h): their order, names and keys, that the phase only moves forward, and that the blocker of the hidden setting
// (mcla_hang_close_at) runs once, at its step only. A program of its own: it needs no game and no ReXGlue, and exits 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_close_phases_test, then run <build dir>/larecomp_close_phases_test (exit 0 = passed).

#include <cstdio>
#include <cstring>
#include <string>

#include "close_phases.h"

namespace phase = larecomp::closephase;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what.c_str());
  }
}

bool Has(const char* text, const char* part) { return std::strstr(text, part) != nullptr; }

void TestThePhases() {
  Check(phase::kPhaseCount == 17, "17 steps");
  // The order the close runs in, written out here on its own (the app's calls follow it).
  const char* order[] = {"armed",        "renderer_stop",     "run_ended",        "stop",           "title_unload",    "stop_returned",
                         "shutdown_listener", "shutdown_builds", "shutdown_discord", "shutdown_timer", "shutdown_settings", "shutdown_log",
                         "shutdown_done", "release",           "released",          "finish_flush",   "finish_exit"};
  for (size_t i = 0; i < phase::kPhaseCount; ++i) {
    const phase::Info& info = phase::kTable[i];
    Check(static_cast<size_t>(info.phase) == i, std::string("the table row ") + std::to_string(i) + " is its phase");
    Check(std::strcmp(info.key, order[i]) == 0, std::string("step ") + std::to_string(i) + " is " + order[i]);
    Check(info.name[0] != 0 && info.inside[0] != 0, std::string("step ") + order[i] + " has its words");
    for (size_t j = i + 1; j < phase::kPhaseCount; ++j) {
      Check(std::strcmp(info.key, phase::kTable[j].key) != 0 && std::strcmp(info.name, phase::kTable[j].name) != 0, "keys and names are unique");
    }
    bool key_ok = true;
    for (const char* c = info.key; *c; ++c) key_ok = key_ok && ((*c >= 'a' && *c <= 'z') || *c == '_');
    Check(key_ok, std::string("the key of ") + order[i] + " is lower case and underscores");
    phase::Phase parsed = phase::Phase::kCount;
    const bool known = phase::FromKey(info.key, &parsed);
    if (info.phase == phase::Phase::kArmed) {
      Check(!known, "the start of the close is no value of the setting");
    } else {
      Check(known && parsed == info.phase, std::string("the key ") + info.key + " names its step");
    }
  }
  phase::Phase out = phase::Phase::kCount;
  Check(!phase::FromKey("", &out) && !phase::FromKey("nonsense", &out) && !phase::FromKey("Stop", &out), "an empty, unknown or wrongly written key names no step");
  Check(Has(phase::Describe(phase::Phase::kStopEntered).inside, "no callback"), "the SDK's steps are said to have no callback, not guessed");
  Check(Has(phase::Describe(phase::Phase::kTitleUnload).inside, "no callback"), "the same after OnTitleUnload");

  // Forward only.
  phase::ResetForTest();
  Check(phase::Current() == phase::Phase::kArmed, "the close starts armed");
  Check(phase::Enter(phase::Phase::kStopEntered), "moving forward moves");
  Check(!phase::Enter(phase::Phase::kRunEnded), "moving back does not (StopBeforeTitleEnds runs again from OnShutdown)");
  Check(phase::Current() == phase::Phase::kStopEntered, "and the phase stays");
  Check(!phase::Enter(phase::Phase::kStopEntered), "the same phase twice is no move");
  Check(phase::Enter(phase::Phase::kFinishExit) && phase::Current() == phase::Phase::kFinishExit, "a step may be skipped (a batch action never runs OnRun)");

  // The blocker of the hidden setting: once, at its step.
  static int blocked_calls;
  static phase::Phase blocked_at;
  blocked_calls = 0;
  blocked_at = phase::Phase::kCount;
  auto blocker = [](phase::Phase p) {
    ++blocked_calls;
    blocked_at = p;
  };
  phase::ResetForTest();
  phase::BlockAt(phase::Phase::kTitleUnload);
  phase::Enter(phase::Phase::kStopEntered, blocker);
  Check(blocked_calls == 0, "an earlier step does not block");
  phase::Enter(phase::Phase::kTitleUnload, blocker);
  Check(blocked_calls == 1 && blocked_at == phase::Phase::kTitleUnload, "the named step blocks");
  phase::Enter(phase::Phase::kTitleUnload, blocker);
  phase::Enter(phase::Phase::kShutdownLog, blocker);
  Check(blocked_calls == 1 && phase::BlockedAt() == phase::Phase::kCount, "once only, and the block is spent");
  phase::ResetForTest();
  phase::BlockAt(phase::Phase::kShutdownBuilds);
  phase::Enter(phase::Phase::kShutdownLog, blocker);
  Check(blocked_calls == 1, "a step the close jumped over blocks nothing");
  // ... not even when the close enters it late: the phase is already past it, so it is no step of this close any more.
  phase::Enter(phase::Phase::kShutdownBuilds, blocker);
  Check(blocked_calls == 1 && phase::BlockedAt() == phase::Phase::kShutdownBuilds && phase::Current() == phase::Phase::kShutdownLog,
        "a skipped step entered late neither blocks nor moves the phase back");
  phase::ResetForTest();
}

// A title unload that is not a close (the in-process restart, a failed launch) moves nothing, and the next real close is named from its first step.
void TestATitleUnloadOutsideAClose() {
  static int blocked_calls;
  static phase::Phase blocked_at;
  blocked_calls = 0;
  blocked_at = phase::Phase::kCount;
  auto blocker = [](phase::Phase p) {
    ++blocked_calls;
    blocked_at = p;
  };
  phase::ResetForTest();
  phase::BlockAt(phase::Phase::kStopEntered);
  Check(!phase::EnterTitleUnload(blocker) && phase::Current() == phase::Phase::kArmed, "a title unload before any close moves no phase");
  phase::Enter(phase::Phase::kRunEnded, blocker);
  Check(!phase::EnterTitleUnload(blocker) && phase::Current() == phase::Phase::kRunEnded, "nor one after the end of OnRun when OnStop has not been entered");
  Check(blocked_calls == 0 && phase::BlockedAt() == phase::Phase::kStopEntered, "and blocks nothing");
  phase::Enter(phase::Phase::kStopEntered, blocker);
  Check(blocked_calls == 1 && blocked_at == phase::Phase::kStopEntered && phase::Current() == phase::Phase::kStopEntered,
        "the close that follows blocks at OnStop, the earlier step, and the report would name that step (not title unload)");

  // During a close the unload is a step like the others: it moves the phase, once, and blocks when it is the one named.
  phase::ResetForTest();
  blocked_calls = 0;
  phase::BlockAt(phase::Phase::kTitleUnload);
  phase::Enter(phase::Phase::kStopEntered, blocker);
  Check(blocked_calls == 0 && phase::EnterTitleUnload(blocker) && phase::Current() == phase::Phase::kTitleUnload, "inside a close the title unload moves the phase");
  Check(blocked_calls == 1 && blocked_at == phase::Phase::kTitleUnload, "and blocks when it is the step named");
  Check(!phase::EnterTitleUnload(blocker) && blocked_calls == 1, "a second unload moves nothing");
  phase::ResetForTest();
}

}  // namespace

int main() {
  TestThePhases();
  TestATitleUnloadOutsideAClose();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
