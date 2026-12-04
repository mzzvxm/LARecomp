#include "cut_request.h"
#include "denoiser_history.h"
#include "temporal_camera.h"

#include <cmath>
#include <iostream>

namespace {

using namespace mcla::gpu;
using namespace mcla::gpu::denoiser_history;

int failures = 0;

void Check(bool passed, std::string_view label) {
  if (!passed) {
    std::cerr << "FAIL " << label << '\n';
    ++failures;
  }
}

FrameFacts Facts(uint64_t id) {
  return {id, {.resource_size = {640, 360}, .rect_size = {640, 360}}};
}

Decision Expect(Stream& stream, const FrameFacts& facts, Mode mode, Cause primary,
                std::optional<uint64_t> previous, bool new_instance = false) {
  const auto decision = stream.Prepare(facts);
  const bool passed = decision.mode == mode && decision.primary == primary &&
      decision.last_submitted == previous && decision.new_instance == new_instance;
  if (!passed) {
    std::cerr << "frame " << facts.id << " expected " << Name(mode) << ' ' << Name(primary)
              << ", actual " << Name(decision.mode) << ' ' << Describe(decision.causes) << '\n';
  }
  Check(passed, "history decision");
  return decision;
}

Decision Submit(Stream& stream, const FrameFacts& facts, Mode mode, Cause primary,
                std::optional<uint64_t> previous, bool new_instance = false) {
  const auto decision = Expect(stream, facts, mode, primary, previous, new_instance);
  Check(stream.Complete(decision, Completion::kSubmitted), "accept executing list");
  Check(stream.last_submitted() == facts.id, "accepted dispatch ID");
  return decision;
}

temporal::Camera Camera(double metres, double yaw, double fov = 0.7) {
  temporal::Camera camera;
  camera.position[0] = metres;
  camera.forward[0] = std::sin(yaw);
  camera.forward[2] = std::cos(yaw);
  camera.right[0] = std::cos(yaw);
  camera.right[2] = -std::sin(yaw);
  camera.up[1] = 1.0;
  camera.near_plane = 0.2;
  camera.aspect = 16.0 / 9.0;
  camera.fov_y = fov;
  return camera;
}

cut::CameraPose Pose(const temporal::Camera& camera) {
  return {{camera.position[0], camera.position[1], camera.position[2]},
          {camera.forward[0], camera.forward[1], camera.forward[2]},
          {camera.up[0], camera.up[1], camera.up[2]}};
}

void CameraSequence() {
  Stream stream({1, 0});
  Submit(stream, Facts(0), Mode::kClearAndRestart, Cause::kFirstUse, {}, true);
  auto before = Camera(0, 0);
  temporal::CutMotion motion;
  for (uint64_t id = 1; id <= 8; ++id) {
    auto facts = Facts(id);
    const auto now = Camera(0.1 * id, 0.02 * id, 0.7 + 0.005 * id);
    const auto cut = temporal::TestCut(now, before, motion);
    Check(!cut.fires, "continuous pan and lens change");
    if (cut.fires) facts.invalidations = Cause::kCameraCut;
    Submit(stream, facts, Mode::kContinue, Cause::kNone, id - 1);
    motion.Accept(cut);
    before = now;
  }

  cut::Requests requests;
  for (uint64_t id = 9; id <= 10; ++id) {
    auto facts = Facts(id);
    const auto now = Camera(0.8 + 0.3 * (id - 8), 0.16 + 0.025 * (id - 8), before.fov_y);
    const auto serial = requests.Submit(uint32_t(id), Pose(now));
    Check(!requests.Take(Pose(before)).hit, "a request waits for the matching rendered view");
    const auto taken = requests.Take(Pose(now));
    Check(taken.hit && taken.serial == serial && !temporal::TestCut(now, before, motion).fires,
          "small explicit cut below the camera threshold");
    if (taken.hit) facts.invalidations = Cause::kRequestedCut;
    Submit(stream, facts, Mode::kRestart, Cause::kRequestedCut, id - 1);
    Check(!requests.Take(Pose(now)).hit, "cut request consumed once");
    before = now;
  }

  auto facts = Facts(11);
  const auto teleported = Camera(450, 0.3, before.fov_y);
  const auto jump = temporal::TestCut(teleported, before, motion);
  Check(jump.by_distance, "renderer cut detects a teleport");
  facts.invalidations = Cause::kTeleport;
  if (jump.fires) facts.invalidations |= Cause::kCameraCut;
  const auto combined = Submit(stream, facts, Mode::kRestart, Cause::kTeleport, 10);
  Check(HasCause(combined.causes, Cause::kCameraCut), "both teleport causes retained");
  motion.Accept(jump);

  facts = Facts(12);
  const auto lens = temporal::TestCut(Camera(450, 0.3, 1.3), teleported, motion);
  Check(lens.by_fov, "renderer cut detects a discontinuous lens change");
  if (lens.fires) facts.invalidations = Cause::kCameraCut;
  Submit(stream, facts, Mode::kRestart, Cause::kCameraCut, 11);
  Submit(stream, Facts(13), Mode::kContinue, Cause::kNone, 12);
  std::cout << "camera pan, requested cuts, teleport and lens decisions checked\n";
}

void UnavailableFrames() {
  Stream stream({1, 0});
  Submit(stream, Facts(0), Mode::kClearAndRestart, Cause::kFirstUse, {}, true);
  auto facts = Facts(1);
  facts.paused = true;
  Submit(stream, facts, Mode::kRestart, Cause::kPause, 0);
  // The replay presented the same update again.
  Expect(stream, facts, Mode::kSkip, Cause::kHeld, 1);
  facts.id = 2;
  facts.availability = Availability::kHeld;
  facts.config.view = 2;
  Expect(stream, facts, Mode::kSkip, Cause::kView, 1);
  facts.id = 3;
  facts.paused = false;
  facts.availability = Availability::kMissingGuides;
  Expect(stream, facts, Mode::kSkip, Cause::kView, 1);
  facts.id = 4;
  facts.availability = Availability::kUsable;
  const auto combined = Submit(stream, facts, Mode::kRestart, Cause::kView, 1);
  for (const auto cause : {Cause::kHeld, Cause::kResume, Cause::kMissingGuides, Cause::kGap}) {
    Check(HasCause(combined.causes, cause), "latch paused replay invalidations");
  }
  facts.id = 5;
  Submit(stream, facts, Mode::kContinue, Cause::kNone, 4);
  facts.id = 7;
  Submit(stream, facts, Mode::kRestart, Cause::kGap, 5);
  facts.id = 8;
  facts.paused = true;
  facts.availability = Availability::kHeld;
  Expect(stream, facts, Mode::kSkip, Cause::kPause, 7);
  facts.id = 9;
  facts.paused = false;
  facts.availability = Availability::kUsable;
  Check(HasCause(Submit(stream, facts, Mode::kRestart, Cause::kPause, 7).causes, Cause::kResume),
        "pause entry and resume on one submitted reset");
  facts.id = 10;
  facts.paused = true;
  Submit(stream, facts, Mode::kRestart, Cause::kPause, 9);
  facts.id = 11;
  facts.paused = false;
  Submit(stream, facts, Mode::kRestart, Cause::kResume, 10);
  std::cout << "pause, held replay, view, missing guides and skipped frame IDs checked\n";
}

void ConfigurationChanges() {
  Stream stream({1, 0});
  const auto initial = Facts(0);
  auto facts = initial;
  Submit(stream, facts, Mode::kClearAndRestart, Cause::kFirstUse, {}, true);
  facts.id = 1;
  facts.config.rect_size[0] -= 8;
  Submit(stream, facts, Mode::kRestart, Cause::kRect, 0);
  facts.id = 2;
  facts.config.output_origin[0] = 4;
  Submit(stream, facts, Mode::kClearAndRestart, Cause::kOrigin, 1);
  facts.id = 3;
  ++facts.config.layout;
  Submit(stream, facts, Mode::kClearAndRestart, Cause::kLayout, 2, true);
  facts.id = 4;
  ++facts.config.resource_size[0];
  Submit(stream, facts, Mode::kClearAndRestart, Cause::kGrid, 3, true);
  facts.id = 5;
  facts.availability = Availability::kSkipped;
  facts.invalidations = Cause::kScene | Cause::kMesh | Cause::kRelight;
  Expect(stream, facts, Mode::kSkip, Cause::kScene, 4);
  facts.id = 6;
  facts.availability = Availability::kUsable;
  facts.invalidations = Cause::kNone;
  const auto scene = Submit(stream, facts, Mode::kRestart, Cause::kScene, 4);
  Check(HasCause(scene.causes, Cause::kMesh) && HasCause(scene.causes, Cause::kRelight), "scene invalidation causes");
  facts.id = 7;
  ++facts.config.backend;
  ++facts.config.route;
  const auto handoff = Submit(stream, facts, Mode::kClearAndRestart, Cause::kBackend, 6, true);
  Check(HasCause(handoff.causes, Cause::kRoute), "backend and route handoff combined");
  facts.id = 8;
  ++facts.config.route;
  facts.availability = Availability::kMissingGuides;
  Expect(stream, facts, Mode::kSkip, Cause::kRoute, 7);
  facts.id = 9;
  --facts.config.route;
  facts.availability = Availability::kUsable;
  Submit(stream, facts, Mode::kClearAndRestart, Cause::kRoute, 7, true);
  std::cout << "rect, origin, layout, grid, scene, mesh, relight and backend/route checked\n";
}

void HeldFrames() {
  Stream stream({1, 0});
  Submit(stream, Facts(0), Mode::kClearAndRestart, Cause::kFirstUse, {}, true);
  const auto held = Expect(stream, Facts(0), Mode::kSkip, Cause::kHeld, 0);
  Check(!held.awaiting_acknowledgement, "ordinary held skip is distinct from acknowledgement wait");
  const auto continued = Submit(stream, Facts(1), Mode::kContinue, Cause::kNone, 0);
  Check(HasCause(continued.causes, Cause::kHeld), "held replay is recorded without restarting");
  Expect(stream, Facts(1), Mode::kSkip, Cause::kHeld, 1);
  const auto gap = Submit(stream, Facts(3), Mode::kRestart, Cause::kGap, 1);
  Check(HasCause(gap.causes, Cause::kHeld), "held replay remains a secondary diagnostic after a real gap");
  std::cout << "held replay alone continues and a held replay with a real gap restarts\n";
}

void LateAcknowledgement() {
  Stream stream({1, 0});
  Submit(stream, Facts(0), Mode::kClearAndRestart, Cause::kFirstUse, {}, true);
  const auto pending = Expect(stream, Facts(1), Mode::kContinue, Cause::kNone, 0);
  const auto waiting = Expect(stream, Facts(0), Mode::kSkip, Cause::kHeld, 0);
  Check(waiting.awaiting_acknowledgement && !HasCause(waiting.causes, Cause::kGap),
        "held update while awaiting submission is a diagnostic skip");

  auto cut = Facts(2);
  cut.invalidations = Cause::kRequestedCut | Cause::kRelight;
  cut.paused = true;
  const auto blocked = Expect(stream, cut, Mode::kSkip, Cause::kRequestedCut, 0);
  Check(blocked.awaiting_acknowledgement && HasCause(blocked.causes, Cause::kPause) &&
            HasCause(blocked.causes, Cause::kRelight), "latch cut, relight and pause while a list awaits submission");
  Check(!stream.Complete(blocked, Completion::kSubmitted), "blocked frame has no decision to submit");
  Check(stream.Complete(pending, Completion::kSubmitted), "submit preceding list after later events arrive");

  auto retry = Facts(2);
  retry.paused = true;
  const auto restart = Expect(stream, retry, Mode::kRestart, Cause::kRequestedCut, 1);
  Check(HasCause(restart.causes, Cause::kPause) && HasCause(restart.causes, Cause::kRelight) &&
            !HasCause(restart.causes, Cause::kGap), "later events survive a successful acknowledgement");

  cut = Facts(3);
  cut.invalidations = Cause::kRequestedCut;
  Check(Expect(stream, cut, Mode::kSkip, Cause::kRequestedCut, 1).awaiting_acknowledgement,
        "another cut arrives while a cut restart awaits submission");
  Check(stream.Complete(restart, Completion::kSubmitted), "submit the earlier cut restart");
  const auto second = Submit(stream, Facts(3), Mode::kRestart, Cause::kRequestedCut, 2);
  Check(HasCause(second.causes, Cause::kResume) && !HasCause(second.causes, Cause::kRelight),
        "second cut and resume survive while earlier relight is consumed");
  Submit(stream, Facts(4), Mode::kContinue, Cause::kNone, 3);
  std::cout << "late acknowledgement retains cut, relight and pause transitions, including another cut\n";
}

void Submission() {
  Stream a({2, 41}), b({2, 42});
  Submit(a, Facts(0), Mode::kClearAndRestart, Cause::kFirstUse, {}, true);
  Submit(b, Facts(9), Mode::kClearAndRestart, Cause::kFirstUse, {}, true);
  auto facts = Facts(1);
  facts.invalidations = Cause::kRequestedCut;
  auto skipped = Expect(a, facts, Mode::kRestart, Cause::kRequestedCut, 0);
  Check(a.Complete(skipped, Completion::kSkipped) && a.last_submitted() == 0, "skip leaves dispatch unaccepted");
  facts.invalidations = Cause::kNone;
  const auto dropped = Expect(a, facts, Mode::kRestart, Cause::kRequestedCut, 0);
  Check(Expect(a, Facts(2), Mode::kSkip, Cause::kNone, 0).awaiting_acknowledgement,
        "pending acknowledgement is visible even without a cause");
  Check(!a.Complete(skipped, Completion::kSubmitted), "stale acknowledgement refused");
  Check(!b.Complete(dropped, Completion::kSubmitted), "different stream acknowledgement refused");
  Submit(b, Facts(10), Mode::kContinue, Cause::kNone, 9);
  Check(a.Complete(dropped, Completion::kDiscarded) && a.last_submitted() == 0,
        "dropped recording leaves dispatch unaccepted");
  const auto replacement = Submit(a, Facts(2), Mode::kClearAndRestart, Cause::kDiscarded, 0, true);
  Check(HasCause(replacement.causes, Cause::kRequestedCut), "dropped cut still pending");
  const auto failed = Expect(a, Facts(3), Mode::kContinue, Cause::kNone, 2);
  Check(a.Complete(failed, Completion::kRecordFailed), "failed NRD preparation requires a clear");
  Submit(a, Facts(4), Mode::kClearAndRestart, Cause::kRecordFailed, 2);
  Submit(a, Facts(5), Mode::kContinue, Cause::kNone, 4);
  Submit(b, Facts(11), Mode::kContinue, Cause::kNone, 10);
  std::cout << "per-light streams and submission, skip, record failure and discard checked\n";
}

}  // namespace

int main() {
  CameraSequence();
  UnavailableFrames();
  ConfigurationChanges();
  HeldFrames();
  LateAcknowledgement();
  Submission();
  if (failures) return 1;
  std::cout << "denoiser history decisions passed\n";
  return 0;
}
