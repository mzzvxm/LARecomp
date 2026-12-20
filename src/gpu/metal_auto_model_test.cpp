#include "metal_auto_model.h"
#include "metal_auto_feedback.h"

#include <array>
#include <cstdio>

using namespace mcla::gpu::metal_auto;

namespace {
int failures = 0;
void Check(bool ok, const char* message) {
  if (!ok) {
    std::printf("FAIL: %s\n", message);
    ++failures;
  }
}

std::array<Candidate, 5> Modes(uint32_t width, uint32_t height) {
  if (width == 3840) return {{{0, 3840, 2160, true}, {1, 2560, 1440, true},
      {2, 2240, 1260, true}, {3, 1920, 1080, true}, {4, 1280, 720, true}}};
  if (width == 2560) return {{{0, 2560, 1440, true}, {1, 1728, 972, true},
      {2, 1536, 864, true}, {3, 1280, 720, true}, {4, 832, 468, false}}};
  return {{{0, width, height, true}, {1, 1280, 720, true},
      {2, 1152, 648, true}, {3, 960, 540, true}, {4, 640, 360, true}}};
}

void Case(uint32_t width, uint32_t height, uint32_t cores, uint32_t generation,
          uint32_t mode, int fps, bool meets, const char* label) {
  const auto actual = Choose(kM4Model, cores, generation, width, height, 240, Modes(width, height));
  if (!(actual.has_supported_mode && actual.mode == mode && actual.fps == fps &&
        actual.meets_target == meets)) {
    std::printf("FAIL: %s (mode %u, fps %d, meets %d)\n", label, actual.mode, actual.fps,
                actual.meets_target);
    ++failures;
  }
}
}  // namespace

int main() {
  Check(!SupportedSize(832, 468, 2560, 1440, 1, 3), "reject rounded unsupported ratio");
  Check(SupportedSize(1280, 720, 2560, 1440, 1, 3), "accept supported ratio");
  Check(!SupportedSize(0, 720, 2560, 1440, 1, 3), "reject empty input");

  // 240 Hz gives 4.167 ms presentation periods. At 1080p even Ultra
  // Performance's predicted p99 is over 16.67 ms, so use Native AA at 30.
  // The fitted 4K Ultra mode predicts 30.34 ms and a 48.98 ms maximum,
  // making it the first mode to meet 30.
  Case(1920, 1080, 10, 4, 0, 30, true, "M4 1080p");
  Case(2560, 1440, 10, 4, 1, 30, true, "M4 1440p");
  Case(3840, 2160, 10, 4, 4, 30, true, "M4 4K");
  Case(1920, 1080, 20, 4, 1, 60, true, "M4 Pro 1080p");
  Case(2560, 1440, 20, 4, 0, 30, true, "M4 Pro 1440p");
  Case(3840, 2160, 20, 4, 0, 30, true, "M4 Pro 4K");
  Case(1920, 1080, 40, 4, 0, 60, true, "M4 Max 1080p");
  Case(2560, 1440, 40, 4, 0, 60, true, "M4 Max 1440p");
  Case(3840, 2160, 40, 4, 1, 60, true, "M4 Max 4K");
  Case(1920, 1080, 8, 1, 4, 30, false, "M1 1080p fallback");
  Case(2560, 1440, 8, 1, 3, 30, false, "M1 1440p supported fallback");
  Case(3840, 2160, 8, 1, 4, 30, false, "M1 4K fallback");

  auto modes = Modes(1920, 1080);
  auto no_tail = kM4Model;
  no_tail.worst_ratio = {1, 1, 1};
  const auto safe = Choose(kM4Model, 8, 1, 1920, 1080, 240, modes);
  const auto ignored = Choose(no_tail, 8, 1, 1920, 1080, 240, modes);
  Check(!safe.meets_target && ignored.meets_target, "worst observed tail affects eligibility");
  auto unsupported = Modes(3840, 2160);
  unsupported[4].supported = false;
  const auto fallback = Choose(kM4Model, 10, 4, 3840, 2160, 240, unsupported);
  Check(fallback.mode == 3 && !fallback.meets_target, "never select an unsupported mode");
  for (auto& mode : modes) mode.supported = false;
  Check(!Choose(kM4Model, 10, 4, 1920, 1080, 240, modes).has_supported_mode,
        "no supported mode is reported");
  Check(!Choose(kM4Model, 10, 4, 0, 1080, 240, Modes(1920, 1080)).has_supported_mode,
        "zero output does not choose a mode");

  Check(EligibleFrame(true, true, true, true, true, true, true), "a settled play frame can be measured");
  Check(!EligibleFrame(false, true, true, true, true, true, true), "a menu or loading frame resets measurement");
  Check(!EligibleFrame(true, true, false, true, true, true, true), "a pending switch resets measurement");
  Check(!EligibleFrame(true, true, true, false, true, true, true), "a plain frame is not measured");
  Check(!EligibleFrame(true, true, true, true, true, false, true), "a pause view is not measured");
  Check(!EligibleFrame(true, true, true, true, true, true, false), "the previous mode is not measured");
  FeedbackWindow window;
  Check(!window.Observe(0, true, 15), "the gameplay settle starts before sampling");
  for (size_t i = 0; i < kFeedbackFrames - 1; ++i)
    Check(!window.Observe(5.0 + double(i) / 60, true, 15), "a partial window never decides");
  const auto measured = window.Observe(10, true, 15);
  Check(measured && measured->median_ms == 15 && measured->p99_ms == 15 &&
            measured->maximum_ms == 15, "a full gameplay window reports GPU statistics");
  Check(!window.Observe(11, true, 15), "a filled window reports only once");
  window.ResetPending();
  for (size_t i = 0; i < kFeedbackFrames + 5 * 60 + 10; ++i)
    Check(!window.Observe(20.0 + double(i) / 60, true, 15),
          "a gap after a decision does not re-arm the window");
  Check(HoldsTarget({15, 15, 20}, 60, 240), "a measured 60 fps target holds");
  std::array<uint32_t, 6> active_key{3840, 2160, 1280, 720, 240, 31};
  uint64_t epoch = 8, last_frame = 99;
  Check(!StartFeedbackKey(active_key, active_key, epoch, window, last_frame) &&
            epoch == 8 && last_frame == 99,
        "an unchanged key keeps the completed measurement");
  const std::array<uint32_t, 6> resized_key{2560, 1440, 1280, 720, 240, 31};
  Check(StartFeedbackKey(resized_key, active_key, epoch, window, last_frame) &&
            active_key == resized_key && epoch == 9 && last_frame == 0,
        "a new key resets its feedback epoch and last frame");
  Check(!window.Observe(0, true, 20), "a new key starts a new window");
  for (size_t i = 0; i < kFeedbackFrames - 1; ++i)
    Check(!window.Observe(5.0 + double(i) / 60, true, 20), "a new key collects a full window");
  Check(window.Observe(11, true, 20).has_value(), "a new key permits a new decision");
  Check(!HoldsTarget({15, 17, 20}, 60, 240), "a slow p99 fails the 60 fps target");
  Check(!HoldsTarget({24, 35, 50}, 30, 240), "a 50 ms GPU frame fails the steady target");
  for (size_t spikes = 1; spikes <= 2; ++spikes) {
    FeedbackWindow spike_window;
    spike_window.Observe(0, true, 20);
    std::optional<MeasuredGpu> spike_result;
    for (size_t i = 0; i < kFeedbackFrames; ++i)
      spike_result = spike_window.Observe(5.0 + double(i) / 60, true,
                                          i < spikes ? 50 : 20);
    Check(spike_result && spike_result->maximum_ms == 50 &&
              HoldsTarget(*spike_result, 30, 240) == (spikes == 1),
          spikes == 1 ? "one slow frame does not lower the choice" :
                        "two slow frames fail the target");
  }
  const auto slower = Correction(kM4Model, 10, 4, 2560, 1440, 240, Modes(2560, 1440), 1, 30);
  Check(slower.has_supported_mode && slower.mode == 2 && slower.fps == 30,
        "a failed target moves to a supported less sharp 30 fps choice");
  const auto exhausted = Correction(kM4Model, 10, 4, 3840, 2160, 240, Modes(3840, 2160), 4, 30);
  Check(!exhausted.has_supported_mode, "no correction moves back to a sharper mode");
  // When no remaining candidate reaches 60, the chooser tries 30 before
  // falling back. A failed 30 choice instead advances to the next mode.
  auto slow_modes = Modes(2560, 1440);
  const auto fallback_30 = Correction(kM4Model, 10, 4, 2560, 1440, 240, slow_modes, 0, 60);
  Check(fallback_30.has_supported_mode && fallback_30.fps == 30 && fallback_30.mode == 1,
        "a failed 60 fps choice can fall to 30 fps");
  auto last_only = Modes(3840, 2160);
  for (size_t i = 0; i != 4; ++i) last_only[i].supported = false;
  const auto last_fast = Choose(kM4Model, 40, 4, 3840, 2160, 240, last_only);
  const auto last_slow = Correction(kM4Model, 40, 4, 3840, 2160, 240, last_only, 4, 60);
  Check(last_fast.mode == 4 && last_fast.fps == 60 && last_fast.meets_target &&
            last_slow.mode == 4 && last_slow.fps == 30 && last_slow.meets_target,
        "the last supported 60 fps mode can fall to 30");
  CorrectionHistory history;
  const CorrectionHistory::Key key{2560, 1440, 240, 15};
  Check(!history.Find(key), "a new configuration has no correction");
  Check(history.Record(key, slower), "the first correction is recorded");
  Check(!history.Record(key, fallback_30), "a second correction is refused");
  Check(history.Find(key) && history.Find(key)->mode == slower.mode,
        "returning to a configuration keeps its correction");
  const auto restored = RestoreCorrection(history, key, fallback_30);
  Check(restored.mode == slower.mode && restored.fps == slower.fps,
        "the saved decision replaces the freshly calculated one");
  const auto fresh = RestoreCorrection(history, {2560, 1440, 120, 15}, fallback_30);
  Check(fresh.mode == fallback_30.mode && fresh.fps == fallback_30.fps,
        "a new key keeps the freshly calculated decision");
  Check(!history.Find({2560, 1440, 120, 15}), "a new refresh is a separate configuration");
  CorrectionHistory assessments;
  Decision current;
  current.has_supported_mode = true;
  current.mode = 0;
  current.fps = 60;
  const auto held = Assess({15, 15, 20}, kM4Model, 10, 4, key, slow_modes, current, assessments);
  Check(held.held && !held.attempted && !assessments.Find(key), "a held target makes no correction");
  const auto failed_fast = Assess({20, 21, 22}, kM4Model, 10, 4, key, slow_modes, current, assessments);
  Check(failed_fast.attempted && failed_fast.correction.mode == 1 && failed_fast.correction.fps == 30,
        "a failed 60 fps target can choose 30 fps");
  const auto repeated = Assess({40, 45, 55}, kM4Model, 10, 4, key, slow_modes, current, assessments);
  Check(!repeated.attempted, "a configuration cannot correct twice");
  CorrectionHistory slow_assessments;
  current.mode = 1;
  current.fps = 30;
  const auto failed_slow = Assess({30, 35, 51}, kM4Model, 10, 4, key, slow_modes, current, slow_assessments);
  Check(failed_slow.attempted && failed_slow.correction.mode == 2,
        "a failed 30 fps target steps down");
  window.Reset();
  window.Observe(0, true, 20);
  window.Observe(6, true, 20);
  window.Observe(7, false, 20);
  Check(!window.Observe(8, true, 20), "a menu starts a new gameplay settle");
  for (size_t i = 0; i < kFeedbackFrames; ++i)
    Check(!window.Observe(9.0 + double(i) / 100, true, 20),
          "a menu requires another five seconds of settled gameplay");
  for (size_t i = 0; i < kFeedbackFrames - 1; ++i)
    Check(!window.Observe(13.0 + double(i) / 60, true, 20),
          "a menu discards the partially collected samples");
  Check(window.Observe(20, true, 20).has_value(), "a fresh full window decides after a menu");
  if (!failures) std::puts("PASS: automatic MetalFX model");
  return failures ? 1 : 0;
}
