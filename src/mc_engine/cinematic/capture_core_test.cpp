// Check of capture mode's pure half (capture_core.h): the fixed step in the game's ticks, the frame tag, the hand-over book, the
// gate's books, the take's books, the scene clock and the ffmpeg command line. A program of its own: it needs no game, no
// ReXGlue, no renderer and no log, and exits 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_capture_test      (CMakeLists.txt)
//   <build dir>/larecomp_capture_test
//
// The compile by hand (the MSVC-targeting clang++, include path src/mc_engine/cinematic):
//   clang++ -std=c++23 src/mc_engine/cinematic/capture_core_test.cpp src/mc_engine/cinematic/capture_core.cpp -o capture_core_test.exe
//
// The part that matters is TestPipeline: the two threads of the game and the render thread's one-frame lead, replayed as an
// event list, with the first capture's way of tagging (a frame is whatever the update count was at its swap) and with the
// hand-over's stamp. The first fails with the original capture symptom (a repeated first frame, the last frame cut off); the second
// is exact whatever the render thread's lead was when the take began.

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <initializer_list>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "capture_core.h"
#include "director/shot_schedule_rules.h"

using namespace mc::cinematic::capture;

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

void CheckU(uint64_t got, uint64_t want, const std::string& what) {
    ++g_checks;
    if (got != want) {
        ++g_failed;
        std::printf("FAILED: %s: got %llu, want %llu\n", what.c_str(), static_cast<unsigned long long>(got),
                    static_cast<unsigned long long>(want));
    }
}

void CheckEq(const std::string& got, const std::string& want, const std::string& what) {
    ++g_checks;
    if (got != want) {
        ++g_failed;
        std::printf("FAILED: %s: got '%s', want '%s'\n", what.c_str(), got.c_str(), want.c_str());
    }
}

void CheckNum(double got, double want, const std::string& what, double tol = 1e-9) {
    ++g_checks;
    if (!(std::fabs(got - want) <= tol)) {
        ++g_failed;
        std::printf("FAILED: %s: got %.9g, want %.9g\n", what.c_str(), got, want);
    }
}

void TestShotScheduleCollisions() {
    using mc::cinematic::director::shot_schedule::Error;
    using mc::cinematic::director::shot_schedule::ValidateSortedTimes;
    const auto validate = [](std::initializer_list<double> times, double start = 0.0, double step = 0.03125) {
        return ValidateSortedTimes({times.begin(), times.size()}, start, step);
    };
    Check(validate({0.03125, 0.03125}) == Error::kFilenameCollision, "equal still times are refused");
    Check(validate({0.0016, 0.0018}, 0.0002, 0.001) == Error::kFilenameCollision, "one PNG millisecond can span two steps");
    Check(validate({0.060, 0.075}) == Error::kStepCollision, "different PNG milliseconds can select the same step");
    Check(validate({0.0, 0.020}) == Error::kStepCollision, "zero and a first-step request share the first capture gate");
    Check(validate({0.0625, 0.078125}) == Error::kStepCollision, "the exact midpoint selects the earlier update");
    Check(validate({0.074, 0.086}, 0.010) == Error::kStepCollision, "a seek offsets the update grid from zero");
    Check(validate({0.0625, std::nextafter(0.078125, 1.0)}) == Error::kNone, "distinct PNG milliseconds on adjacent steps pass");
    Check(validate({std::numeric_limits<double>::max()}) == Error::kRange, "an overflowing PNG millisecond is refused");
}

// ---------------------------------------------------------------------------------------------------------------- the step

void TestStep() {
    Check(CaptureRigMatches(-1, 4) && CaptureRigMatches(1, 1) && !CaptureRigMatches(1, 4) &&
              !CaptureRigMatches(1, -1),
          "capture rig guard accepts only the requested native rig");
    Check(CanArmCaptureRig(false, 5, 5) && !CanArmCaptureRig(true, 5, 5) &&
              !CanArmCaptureRig(false, 5, 6),
          "capture rig guard cannot be armed after capture begins or ends");
    // The game's timebase is 49.875 MHz: a step of 1/n s is that many ticks, exactly for these rates.
    CheckU(StepTicksForFps(60.0), 831250, "60 fps is 831250 ticks");
    CheckU(StepTicksForFps(30.0), 1662500, "30 fps is 1662500 ticks");
    CheckU(StepTicksForFps(24.0), 2078125, "24 fps is 2078125 ticks");
    CheckU(StepTicksForFps(120.0), 415625, "120 fps is 415625 ticks");
    const uint64_t t240 = StepTicksForFps(240.0);
    Check(t240 == 207812 || t240 == 207813, "240 fps is 207812.5 ticks, rounded");
    CheckU(StepTicksForFps(0.0), 0, "0 is not set");
    CheckU(StepTicksForFps(-5.0), 0, "a negative rate is not set");
    CheckU(StepTicksForFps(std::nan("")), 0, "NaN is not set");
    CheckU(StepTicksForFps(5.0), StepTicksForFps(10.0), "below 10 fps the step is 10 fps's");
    CheckU(StepTicksForFps(5000.0), StepTicksForFps(1000.0), "above 1000 fps the step is 1000 fps's");
    CheckU(ScenePreviewStepTicks(1.0 / 60.0, 0.0), 831250, "the authored step also fixes the preview timer");
    CheckU(ScenePreviewStepTicks(1.0 / 60.0, 30.0), 1662500, "an explicit transport rate overrides the scene step");
    CheckU(ScenePreviewStepTicks(0.0, 0.0), 0, "releasing a scene leaves no preview step");
    CheckNum(ClampFps(0.0), 0.0, "ClampFps(0)");
    CheckNum(ClampFps(60.0), 60.0, "ClampFps(60)");
    CheckNum(ClampFps(1e9), kMaxFps, "ClampFps clamps up");
    // (the game's tick is a float constant, 2.0050125e-8, a hair under 1 / 49.875 MHz: the rate comes back to six decimals)
    CheckNum(FpsForStepTicks(831250), 60.0, "831250 ticks is 60 fps", 2e-6);
    CheckNum(FpsForStepTicks(2078125), 24.0, "2078125 ticks is 24 fps", 2e-6);
    CheckNum(FpsForStepTicks(0), 0.0, "no ticks, no rate");
    CheckNum(StepMsForTicks(831250), 1000.0 / 60.0, "the step in ms", 1e-6);
    for (const double fps : {10.0, 24.0, 25.0, 30.0, 48.0, 50.0, 60.0, 90.0, 120.0, 144.0}) {
        const double back = FpsForStepTicks(StepTicksForFps(fps));
        CheckNum(back, fps, "fps -> ticks -> fps at " + std::to_string(fps), fps * 1e-6);
    }
}

void TestTakeSceneClock() {
    Check(!RefuseUnsettledPlayer(false, false), "authored capture waits for a pending player before the timeout");
    Check(RefuseUnsettledPlayer(true, false), "authored capture refuses a pending player at the timeout");
    Check(!RefuseUnsettledPlayer(true, true), "the existing timeout fallback can proceed when the player is settled");
    const auto on_key = PlanTakeSceneClock(12.0, 60.0);
    const auto earlier = PlanTakeSceneClock(12.0001, 60.0);
    const auto later = PlanTakeSceneClock(12.000604, 60.0);
    CheckNum(on_key.t0, 721.0 / 60.0, "an on-grid key starts at the next grid point", 0.0);
    Check(earlier.t0 == later.t0 && earlier.t0 == on_key.t0, "key arrivals within the same step pin the same time");
    CheckNum(PlanTakeSceneClock(0.0, 60.0).t0, 1.0 / 60.0, "a key at zero starts one step later", 0.0);
    CheckNum(PlanTakeSceneClock(0.3, 10.0).t0, 0.4, "a decimal grid key rounds to its grid point before choosing the next", 0.0);
    CheckNum(PlanTakeSceneClock(0.29999, 10.0).t0, 3.0 / 10.0, "an off-grid key starts at the next grid point", 1e-16);

    const auto explicit_start = PlanTakeSceneClock(12.005, 59.94, 3.123456789123456);
    CheckNum(explicit_start.Time(0), 3.123456789123456, "an explicit start is used exactly", 0.0);
    CheckNum(PlanTakeSceneClock(0.02, 60.0, 0.0).Time(0), 0.0, "zero is a valid explicit start", 0.0);
    CheckNum(explicit_start.step, 1.0 / 59.94, "take time uses the video and audio rate", 0.0);
    CheckNum(explicit_start.Time(50'000), 3.123456789123456 + 50'000 * (1.0 / 59.94), "long takes use direct frame indexing", 0.0);

    const auto range = PlanTakeSceneClock(5.0, 32.0, 5.0);
    Check(!range.PastEnd(31, 6.0, -1.0) && range.PastEnd(32, 6.0, -1.0), "the Director range contains 32 frames with an exclusive end");
    Check(!range.PastEnd(32, -1.0, 6.0) && range.PastEnd(33, -1.0, 6.0), "the scene end is included only if it is on the take grid");
    Check(!range.PastEnd(100'000, -1.0, -1.0), "a take without an end can continue");

    CheckNum(StepToTakeKey(11.99, 0.033, 12.0, false), 0.01, "a late update reaches the authored key without going past it");
    CheckNum(StepToTakeKey(11.0, 0.033, 12.0, false), 0.033, "ordinary updates before the key keep their step");
    CheckNum(StepToTakeKey(0.0, 0.033, 0.0, true), 0.0, "a capture at zero waits on the key when readiness opens");
    CheckNum(StepToTakeKey(12.0, 0.033, 12.0, false), 0.033, "regular playback can leave a key when no take started");
}

void TestAuthoredPause() {
    using Step = TakePause::Step;
    TakePause pause;
    Check(pause.Update(1, true, true, false, true) == Step::kInterrupted,
          "an unauthored guest pause fails the take");
    Check(!pause.Begin(2, 2, 10, false) && !pause.Active(), "a refused Start cannot arm the pause guard");
    Check(pause.Begin(2, 2, 10, true) && !pause.Begin(2, 2, 10, true), "only one authored cycle can be active");
    Check(pause.Update(3, true, false, false, true) == Step::kHold &&
          pause.Update(4, true, true, false, true) == Step::kHold,
          "B waits for the pause movie as well as the guest pause");
    Check(pause.Update(5, true, true, false, true) == Step::kHold &&
          pause.Update(6, true, true, false, false) == Step::kHold &&
          pause.Update(7, true, true, false, true) == Step::kSendB, "B waits for the hold and a free pad");
    Check(pause.Update(8, true, true, false, true) == Step::kHold &&
          pause.Update(9, false, true, false, true) == Step::kHold &&
          pause.Update(10, false, false, false, true) == Step::kHold && !pause.Active(),
          "the first clear frame still holds time and releases the cycle");
    const TakeSceneClock clock{0, 1};
    Check(!clock.PastEnd(pause.SceneFrame(10), 3, -1) && clock.PastEnd(pause.SceneFrame(11), 3, -1),
          "a held scene clock cannot reach the exclusive end early");
    Check(pause.Begin(11, 1, 10, true) && pause.Update(12, true, true, false, true) == Step::kHold &&
          pause.Update(12, true, true, false, true) == Step::kHold &&
          pause.Update(13, true, true, false, true) == Step::kSendB &&
          pause.Update(14, false, false, false, true) == Step::kHold &&
          pause.SceneFrame(2) == 2 && pause.SceneFrame(9) == 2 && pause.SceneFrame(11) == 3 &&
          pause.SceneFrame(13) == 3 && pause.SceneFrame(15) == 4,
          "two cycles preserve the scene tick before, between and after the held updates");
    Check(pause.Begin(15, 1, 10, true) &&
          pause.Update(16, true, true, true, true) == Step::kInterrupted,
          "an authored pause still fails on world loss or a transport hold");
    pause = {};
    Check(pause.Begin(1, 2, 3, true) && pause.Update(4, true, false, false, true) == Step::kTimeout,
          "the take times out if the menu never opens");
    pause = {};
    Check(pause.Begin(1, 2, 3, true) && pause.Update(2, true, true, false, true) == Step::kHold &&
          pause.Update(3, false, false, false, true) == Step::kInterrupted,
          "an early menu exit fails before B is sent");
    pause = {};
    Check(pause.Begin(1, 1, 3, true) && pause.Update(2, true, true, false, true) == Step::kHold &&
          pause.Update(3, true, true, false, true) == Step::kSendB &&
          pause.Update(6, true, true, false, true) == Step::kTimeout,
          "the take times out if B does not close the menu");
}

// ---------------------------------------------------------------------------------------------------------------- the tag

void TestTag() {
    const uint64_t t = MakeTag(7397, true);
    Check(TagIsCapture(t), "a take frame's tag says so");
    CheckU(TagUpdate(t), 7397, "and carries its update");
    const uint64_t n = MakeTag(7396, false);
    Check(!TagIsCapture(n), "a frame before the take is not one");
    CheckU(TagUpdate(n), 7396, "its update is kept");
    Check(n != 0, "a tag for update 1 or more is never 0 (0 means no tag)");
    CheckU(TagUpdate(MakeTag(~0ull, true)), kTagUpdateMask, "the update fits 62 bits");
}

// ---------------------------------------------------------------------------------------------------------------- the hand-over

void TestHandOver() {
    HandOverBook b;
    HandOver h = b.Note(1, false, 0);
    Check(h.tag != 0 && !h.take_frame && !h.repeat, "an update with no take: a tag, not a take frame");
    CheckU(TagUpdate(h.tag), 1, "its tag is its update");
    h = b.Note(1, false, 0);
    Check(h.repeat && h.tag == 0 && !h.take_frame, "the same update again is a repeat with no tag");
    CheckU(b.Repeats(), 1, "one repeat counted");
    h = b.Note(0, true, 1);
    Check(h.tag == 0 && !h.repeat, "update 0 (nothing has run) has no frame");

    b.BeginTake();
    h = b.Note(10, true, 11);
    Check(!h.take_frame, "an update before the take's first is not a take frame");
    h = b.Note(11, true, 11);
    Check(h.take_frame && TagIsCapture(h.tag) && TagUpdate(h.tag) == 11, "the take's first update is its first frame");
    h = b.Note(12, true, 11);
    Check(h.take_frame, "and the next");
    h = b.Note(12, true, 11);
    Check(h.repeat && !h.take_frame, "a repeat inside a take is not a take frame (one picture per update)");
    CheckU(b.Handed(), 2, "two frames handed over");
    h = b.Note(13, false, 11);
    Check(!h.take_frame && h.tag != 0, "after the take ended, frames are not take frames");
    CheckU(b.Handed(), 2, "and are not counted");
    b.BeginTake();
    CheckU(b.Handed(), 0, "a new take starts the count again");
}

// ---------------------------------------------------------------------------------------------------------------- the gate

void TestGate() {
    CheckU(FramesNeeded(0, 0, false), 0, "no frame handed, none needed");
    CheckU(FramesNeeded(5, 0, false), 5, "lock-step: every frame handed over");
    CheckU(FramesNeeded(5, 1, false), 4, "a lag of one: one frame behind is allowed");
    CheckU(FramesNeeded(1, 2, false), 0, "the lag never goes below zero");
    CheckU(FramesNeeded(5, 2, true), 5, "at the end the lag does not count");

    GateBook g;
    Check(g.Met(0), "nothing needed is met at once");
    Check(!g.Met(1), "a frame is needed");
    g.captured = 1;
    Check(g.Met(1), "met when it is read back");
    CheckU(static_cast<uint64_t>(g.TimedOut(3)), 2, "a timeout gives up on the two frames short");
    Check(g.Met(3), "and the books say it is met now");
    CheckU(g.timeouts, 1, "one timeout");
    Check(!g.off, "the gate is still on");
    g.NoteMet();
    CheckU(g.consecutive_timeouts, 0, "a met wait clears the run");
    g.TimedOut(4);
    g.TimedOut(5);
    Check(!g.off, "two in a row: still on");
    g.TimedOut(6);
    Check(g.off, "three in a row: the game is not held for the rest of the take");
    CheckU(g.timeouts, 4, "four timeouts in all");
    GateBook late;
    late.captured = 5;
    CheckU(static_cast<uint64_t>(late.TimedOut(4)), 0, "a timeout that finds the books ahead gives up on nothing");
}

// The game thread's wait at the gate, against threads (the VERIFY-EXIT V02 case: a close during a take left the game thread here for the gate's whole
// timeout, in a host wait that the SDK's stop request cannot end, so the title's termination found its main thread running).
struct GateRig {
    std::mutex mutex;
    std::condition_variable cv;
    GateBook book;                       // mutex
    std::atomic<uint64_t> progress{0};
    std::atomic<bool> closing{false};

    // What the capture's glue does: the render thread reads a frame back (CaptureFrameDone) ...
    void FrameDone() {
        progress.fetch_add(1);
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++book.captured;
        }
        cv.notify_all();
    }
    // ... and the close (CaptureCloseNow).
    void CloseNow() {
        closing.store(true);
        {
            std::lock_guard<std::mutex> lock(mutex);
        }
        cv.notify_all();
    }
    GateEnd Wait(uint64_t needed, int timeout_ms, int slice_ms, double* took_ms) {
        const auto t0 = std::chrono::steady_clock::now();
        std::unique_lock<std::mutex> lock(mutex);
        const GateEnd end = WaitAtGate(lock, cv, [&] { return book.Met(needed); }, [&] { return progress.load(); }, [&] { return closing.load(); }, timeout_ms,
                                       slice_ms);
        if (took_ms) *took_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return end;
    }
};

void TestWaitAtGate() {
    double ms = 0;
    {  // met at once: no wait, and a gate that is met is met whatever the close says
        GateRig r;
        r.book.captured = 3;
        Check(r.Wait(3, 3000, 200, &ms) == GateEnd::kMet && ms < 500, "gate: frames already read back: met at once");
        r.CloseNow();
        Check(r.Wait(3, 3000, 200, &ms) == GateEnd::kMet && ms < 500, "gate: met and closing: met");
        Check(r.Wait(4, 3000, 200, &ms) == GateEnd::kClosing && ms < 500, "gate: a frame short and closing: closing, at once");
    }
    {  // the close comes while the game thread waits (the render thread is gone: the frame never arrives)
        GateRig r;
        std::thread closer([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            r.CloseNow();
        });
        const GateEnd end = r.Wait(1, 3000, 200, &ms);
        closer.join();
        Check(end == GateEnd::kClosing, "gate: closed during the wait: it ends as closing, not as a timeout");
        Check(ms >= 60 && ms < 1500, "gate: and at once (" + std::to_string(ms) + " ms for a 3000 ms timeout)");
    }
    {  // a close whose notify is lost is found by the next slice
        GateRig r;
        std::thread closer([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            r.closing.store(true);  // no notify
        });
        const GateEnd end = r.Wait(1, 3000, 40, &ms);
        closer.join();
        Check(end == GateEnd::kClosing && ms < 1500, "gate: a close with no wake-up is seen at the next slice");
    }
    {  // the frame arrives
        GateRig r;
        std::thread renderer([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            r.FrameDone();
        });
        const GateEnd end = r.Wait(1, 3000, 200, &ms);
        renderer.join();
        Check(end == GateEnd::kMet && ms < 1500, "gate: the frame read back ends the wait");
    }
    {  // nothing moves: the timeout, after the timeout
        GateRig r;
        const GateEnd end = r.Wait(1, 150, 200, &ms);
        Check(end == GateEnd::kTimedOut, "gate: nothing moved: timed out");
        Check(ms >= 140 && ms < 2000, "gate: after the timeout, not before (" + std::to_string(ms) + " ms for 150)");
    }
    {  // something moves (a slow writer that keeps finishing frames): not a timeout while it does
        GateRig r;
        std::atomic<bool> stop{false};
        std::thread writer([&] {
            for (int i = 0; i < 8 && !stop.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                r.progress.fetch_add(1);  // written, not a frame the gate needs
            }
        });
        const GateEnd end = r.Wait(1, 150, 200, &ms);
        stop.store(true);
        writer.join();
        Check(end == GateEnd::kTimedOut, "gate: a writer that moves and then stops: timed out in the end");
        Check(ms >= 400, "gate: the timeout counts from the last thing that moved (" + std::to_string(ms) + " ms: 8 x 40 ms of progress + 150)");
    }
}

// ---------------------------------------------------------------------------------------------------------------- the take

void TestTake() {
    TakeBook t;
    t.Begin(100);
    Check(t.OnFrame(100, false), "the first frame is the first update");
    Check(t.OnFrame(101, false), "the next update follows");
    Check(!t.OnFrame(101, false), "a repeated update is out of order");
    Check(!t.OnFrame(104, false), "a missing update is out of order");
    Check(t.OnFrame(105, true), "the next in a row after that is fine, lost or not");
    CheckU(t.Rows(), 5, "five rows");
    CheckU(t.Lost(), 1, "one lost");
    CheckU(t.Anomalies(), 2, "two anomalies");
    CheckU(t.FirstUpdate(), 100, "the first update");
    CheckU(t.LastUpdate(), 105, "the last update");
    CheckU(t.UpdatesRun(106), 6, "updates 100..105 ran");
    CheckU(t.UpdatesRun(100), 0, "no update ran before the first");

    TakeBook u;
    u.Begin(10);
    Check(!u.OnFrame(11, false), "a take whose first frame is not its first update is an anomaly");

    TakeBook ok;
    ok.Begin(7397);
    for (uint64_t k = 7397; k <= 7636; ++k) ok.OnFrame(k, false);
    const Verdict v = Judge(ok, 7637, 240);
    Check(v.exact, "240 frames for 240 updates is exact");
    CheckEq(v.text, "240 frames for 240 updates (7397..7636): exact", "the verdict text");

    TakeBook one_more;
    one_more.Begin(7397);
    one_more.OnFrame(7397, false);
    for (uint64_t k = 7397; k <= 7635; ++k) one_more.OnFrame(k, false);
    one_more.OnFrame(7636, true);
    const Verdict bad = Judge(one_more, 7637, 240);
    Check(!bad.exact, "a repeated first frame and a lost last one are not exact");
    Check(bad.text.find("241 frames captured (1 lost, 1 out of order) for 240 updates (7397..7636)") == 0, "the verdict says what is off: " + bad.text);
    TakeBook mismatch;
    mismatch.Begin(5);
    for (uint64_t k = 5; k <= 9; ++k) mismatch.OnFrame(k, false);
    Check(!Judge(mismatch, 10, 4).exact, "frames handed over that do not match the updates are not exact");
    Check(Judge(mismatch, 10, 5).exact, "five for five is");
}

// ---------------------------------------------------------------------------------------------------------------- the pipeline

// The two threads of the game as an event list. The game thread runs gate(u) -> update u -> hand-over(u) -> gate(u + 1) ...;
// the render thread draws frame k after the hand-over of k and finishes it (swap, "render done") before the hand-over of k + 1.
// With no take the game thread does not wait for it, so at a gate the render thread is a frame behind (frame u - 1 may be
// swapped after update u has started: the late swap). While a take runs the gate waits until every frame handed over is read
// back, as the runtime's gate does.
struct Pipeline {
    // what the take books say
    HandOverBook handover;
    GateBook gate;
    TakeBook take;
    bool stamp_at_handover = true;  // false: the first capture's tagging (the update count at the swap)
    bool eager = false;             // the render thread swaps a frame as soon as it is handed over (else only when it must)

    uint64_t updates = 0;        // the game thread's count (updates that passed the gate)
    bool active = false;
    uint64_t first = 0;
    std::deque<uint64_t> pending_stamp;  // frames the render thread has been handed and has not swapped (at most one: render done)
    std::deque<uint64_t> pending_update; // the update each of them shows
    std::vector<uint64_t> shown;         // the update each take frame really shows, in the order they were read back

    // The render thread finishes the frame it was given: its swap, then the readback if the tag says take frame.
    void RenderOne() {
        const uint64_t stamp = pending_stamp.front();
        const uint64_t shows = pending_update.front();
        pending_stamp.pop_front();
        pending_update.pop_front();
        uint64_t tag = stamp;
        if (!stamp_at_handover) {
            // swap-time tagging: whatever the update count is now; a take frame when it is not before the take's first update
            tag = MakeTag(updates, active && updates >= first);
        }
        if (TagIsCapture(tag)) {
            take.OnFrame(TagUpdate(tag), false);
            shown.push_back(shows);
            ++gate.captured;
        }
    }

    void RenderAll() {
        while (!pending_stamp.empty()) RenderOne();
    }

    // The gate of the next update; `want`: a take is wanted. Returns the update that runs, or 0 when the take ended here.
    uint64_t Gate(bool want) {
        const uint64_t u = updates + 1;
        if (!active && want) {
            active = true;
            first = u;
            handover.BeginTake();
            take.Begin(u);
            gate = GateBook{};
            shown.clear();
        } else if (active) {
            const bool ending = !want;
            // the old gate waited for u - first frames (the updates the take had run), the new one for the frames handed over
            const uint64_t needed = stamp_at_handover ? FramesNeeded(handover.Handed(), 0, ending) : (u - first);
            while (!gate.Met(needed) && !pending_stamp.empty()) RenderOne();
            if (ending) {
                active = false;
                updates = u;
                return 0;
            }
        }
        updates = u;
        return u;
    }

    // The hand-over of the update that just ran: the render thread must have finished the frame it was given before.
    void HandOverUpdate() {
        RenderAll();  // "render done" of the frame before
        const HandOver h = handover.Note(updates, active, first);
        pending_stamp.push_back(h.tag);
        pending_update.push_back(updates);
        if (eager) RenderOne();
    }

    // Updates start and end like the game's loop. The take is wanted from update `from` (its gate) to the gate of `to` (not run).
    void Run(uint64_t from, uint64_t to) { Run(1, from, to); }
    void Run(uint64_t start, uint64_t from, uint64_t to) {
        for (uint64_t u = start;; ++u) {
            const bool want = u >= from && u < to;
            if (Gate(want) == 0) break;
            HandOverUpdate();
            if (u > to + 5) break;  // safety
        }
        RenderAll();  // the game thread went on: the render thread finishes what it was given
    }
};

bool Consecutive(const std::vector<uint64_t>& v, uint64_t first, uint64_t count) {
    if (v.size() != count) return false;
    for (uint64_t i = 0; i < count; ++i) {
        if (v[i] != first + i) return false;
    }
    return true;
}

void TestPipeline() {
    // The take wanted at update 7397 (its gate), up to the gate of 7637: 240 updates, 7397 to 7636.
    {
        Pipeline p;
        p.stamp_at_handover = false;
        p.Run(7397, 7637);
        // the first capture: frame 7396 was still with the render thread when the take began, its swap came after the take's
        // first gate and counted as the take's; the last frame, 7636, was handed over after the count the gate waited for
        CheckU(p.take.Rows(), 240, "swap-time tagging: 240 rows, but...");
        Check(!p.shown.empty() && p.shown.front() == 7396, "swap-time tagging: the first picture is update 7396's, from before the take");
        Check(!p.shown.empty() && p.shown.back() == 7635, "swap-time tagging: the last picture is update 7635's");
        Check(!Consecutive(p.shown, 7397, 240), "swap-time tagging does not give pictures 7397..7636");
    }
    // The stamp, whichever way the render thread runs: behind (swaps a frame only when it has to) or eager.
    for (const bool eager : {false, true}) {
        const std::string how = eager ? " (eager render thread)" : " (lagging render thread)";
        Pipeline p;
        p.eager = eager;
        p.Run(7397, 7637);
        CheckU(p.take.Rows(), 240, "hand-over stamps: 240 rows for 240 updates" + how);
        CheckU(p.take.Anomalies(), 0, "no repeat, nothing out of order" + how);
        CheckU(p.take.Lost(), 0, "nothing lost" + how);
        CheckU(p.take.FirstUpdate(), 7397, "the take starts at 7397" + how);
        CheckU(p.take.LastUpdate(), 7636, "and its last picture is update 7636's" + how);
        Check(Consecutive(p.shown, 7397, 240), "the pictures are exactly updates 7397..7636" + how);
        CheckU(p.handover.Handed(), 240, "240 frames handed over" + how);
        Check(Judge(p.take, 7637, p.handover.Handed()).exact, "exact" + how);
        CheckU(p.gate.captured, 240, "the gate's books agree" + how);
        CheckU(p.pending_stamp.size(), 0, "no frame left with the render thread" + how);
    }
    {
        // a take of one frame, and a take that starts at the very first update
        Pipeline p;
        p.Run(5, 6);
        CheckU(p.take.Rows(), 1, "a one-frame take has one frame");
        CheckU(p.take.Anomalies(), 0, "in order");
        CheckU(p.take.FirstUpdate(), 5, "of update 5");
        Check(Consecutive(p.shown, 5, 1), "and it shows update 5");
        Pipeline q;
        q.Run(1, 31);
        CheckU(q.take.Rows(), 30, "a take from the first update: 30 frames");
        CheckU(q.take.Anomalies(), 0, "in order");
        Check(Consecutive(q.shown, 1, 30), "showing updates 1..30");
    }
    {
        // two takes in one run: each exact (the books start again)
        Pipeline p;
        p.Run(10, 20);
        CheckU(p.take.Rows(), 10, "the first take: 10 frames");
        const uint64_t before = p.updates;
        p.Run(before + 1, before + 5, before + 12);
        CheckU(p.take.Rows(), 7, "the second take: 7 frames");
        CheckU(p.take.Anomalies(), 0, "in order");
        CheckU(p.take.FirstUpdate(), before + 5, "it started where it was asked to");
        Check(Consecutive(p.shown, before + 5, 7), "and shows exactly its updates");
    }
    {
        // a hand-over with no update before it (a screen drawn without the timer) in the middle of a take is no take frame
        Pipeline p;
        p.active = true;
        p.first = 1;
        p.handover.BeginTake();
        p.take.Begin(1);
        p.updates = 1;
        p.HandOverUpdate();
        p.HandOverUpdate();  // the same update again
        p.updates = 2;
        p.HandOverUpdate();
        p.RenderAll();
        CheckU(p.take.Rows(), 2, "two frames for two updates, the repeated hand-over made none");
        CheckU(p.take.Anomalies(), 0, "nothing out of order");
        CheckU(p.handover.Repeats(), 1, "one repeat counted");
    }
}

// ---------------------------------------------------------------------------------------------------------------- the scene clock

void TestClock() {
    VirtualClock c;
    const double step = 1000.0 / 60.0;
    CheckNum(c.NowMs(0, 100, 5000.0, step), 5000.0, "idle: the steady clock");
    CheckNum(c.NowMs(1, 7, 5001.0, step), 5001.0, "idle, the other kind");
    Check(!c.active(), "not active");
    const uint32_t e0 = c.epoch();
    Check(c.SetActive(true), "switching on changes the epoch");
    Check(c.epoch() != e0, "a new epoch");
    Check(!c.SetActive(true), "switching on again does nothing");
    // the first read anchors at the steady clock
    CheckNum(c.NowMs(0, 100, 5010.0, step), 5010.0, "the first read starts where the steady clock is");
    CheckNum(c.NowMs(0, 101, 9999.0, step), 5010.0 + step, "one frame later: one step later, whatever the wall clock says");
    CheckNum(c.NowMs(0, 160, 123.0, step), 5010.0 + 60.0 * step, "sixty frames: a second");
    // the other kind has its own anchor
    CheckNum(c.NowMs(1, 7, 5020.0, step), 5020.0, "the renderer's counter is anchored where it is first read");
    CheckNum(c.NowMs(1, 9, 0.0, step), 5020.0 + 2.0 * step, "two frames on");
    // a gap that would have been a stall on the wall clock is one step on this one
    const double a = c.NowMs(1, 10, 10000.0, step);
    const double b = c.NowMs(1, 11, 10150.0, step);
    CheckNum(b - a, step, "a slow frame (150 ms of wall time) is still one step", 1e-9);
    Check(c.SetActive(false), "switching off changes the epoch again");
    CheckNum(c.NowMs(0, 500, 42.0, step), 42.0, "off: the steady clock");
    c.SetActive(true);
    CheckNum(c.NowMs(0, 500, 6000.0, step), 6000.0, "a new take anchors again, at the steady clock of that moment");
}

// ---------------------------------------------------------------------------------------------------------------- statistics, sink

void TestStats() {
    const Stat none = StatOf({});
    CheckU(none.n, 0, "no values");
    const Stat s = StatOf({4.0, 1.0, 2.0, 3.0, -1.0});
    CheckU(s.n, 4, "the -1 is not a value");
    CheckNum(s.mean, 2.5, "mean");
    CheckNum(s.max, 4.0, "max");
    CheckNum(s.p50, 3.0, "p50 of four is the third");
    CheckEq(FormatStat(s), "2.50/4.00/4.00", "formatted");
    std::vector<double> hundred;
    for (int i = 1; i <= 100; ++i) hundred.push_back(i);
    CheckNum(StatOf(hundred).p95, 96.0, "p95 of 1..100");
}

void TestSink() {
    SinkKind k = SinkKind::kRaw;
    Check(ParseSinkKind("none", &k) && k == SinkKind::kNone, "none");
    Check(ParseSinkKind("ffmpeg", &k) && k == SinkKind::kFfmpeg, "ffmpeg");
    Check(ParseSinkKind("raw", &k) && k == SinkKind::kRaw, "raw");
    Check(!ParseSinkKind("mp4", &k) && k == SinkKind::kNone, "anything else is refused and means none");
    CheckEq(SinkKindName(SinkKind::kFfmpeg), "ffmpeg", "its name");
    // Replay the captured command sequence.
    CheckEq(FfmpegCommandLine("C:\\ffmpeg\\ffmpeg.exe", 3840, 2160, true, 60.0, "-c:v ffv1 -level 3 -g 1 -slices 24 -pix_fmt bgr0",
                              "C:\\take\\take.mkv"),
            "\"C:\\ffmpeg\\ffmpeg.exe\" -y -hide_banner -loglevel warning -f rawvideo -pixel_format bgra -video_size 3840x2160 "
            "-framerate 60 -i - -c:v ffv1 -level 3 -g 1 -slices 24 -pix_fmt bgr0 \"C:\\take\\take.mkv\"",
            "the ffmpeg command line");
    CheckEq(FfmpegCommandLine("ffmpeg", 1280, 720, false, 23.976, "", "o.mkv"),
            "\"ffmpeg\" -y -hide_banner -loglevel warning -f rawvideo -pixel_format rgba -video_size 1280x720 -framerate 23.976 -i - \"o.mkv\"",
            "rgba, a fractional rate, no output options");
}

}  // namespace

int main() {
    TestShotScheduleCollisions();
    TestStep();
    TestTakeSceneClock();
    TestAuthoredPause();
    TestTag();
    TestHandOver();
    TestGate();
    TestWaitAtGate();
    TestTake();
    TestPipeline();
    TestClock();
    TestStats();
    TestSink();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
