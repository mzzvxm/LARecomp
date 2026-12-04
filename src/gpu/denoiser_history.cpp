#include "denoiser_history.h"

#include <bit>

namespace mcla::gpu::denoiser_history {
namespace {

constexpr Cause kReplaceInstance = Cause::kDiscarded | Cause::kFirstUse | Cause::kBackend |
                                   Cause::kRoute | Cause::kLayout | Cause::kGrid;
constexpr Cause kClear = kReplaceInstance | Cause::kOrigin | Cause::kRecordFailed;

Cause Primary(Cause causes) {
  const uint32_t bits = uint32_t(causes);
  return Cause(bits & (0u - bits));
}

Cause Changed(const Configuration& now, const Configuration& before) {
  Cause causes = Cause::kNone;
  if (now.backend != before.backend) causes |= Cause::kBackend;
  if (now.route != before.route) causes |= Cause::kRoute;
  if (now.layout != before.layout) causes |= Cause::kLayout;
  if (now.resource_size != before.resource_size) causes |= Cause::kGrid;
  if (now.input_origin != before.input_origin || now.output_origin != before.output_origin) causes |= Cause::kOrigin;
  if (now.view != before.view) causes |= Cause::kView;
  if (now.rect_size != before.rect_size) causes |= Cause::kRect;
  return causes;
}

}  // namespace

std::string_view Name(Mode mode) {
  switch (mode) {
    case Mode::kSkip: return "skip";
    case Mode::kContinue: return "continue";
    case Mode::kRestart: return "restart";
    case Mode::kClearAndRestart: return "clear-and-restart";
  }
  return "unknown";
}

std::string_view Name(Cause cause) {
  constexpr std::array names{
      "discarded", "first-use", "backend", "route", "layout", "grid", "origin", "record-failed",
      "requested-cut", "teleport", "camera-cut", "view", "pause", "resume", "rect", "scene",
      "mesh", "relight", "missing-guides", "held", "gap"};
  if (cause == Cause::kNone) return "none";
  const auto index = size_t(std::countr_zero(uint32_t(cause)));
  return index < names.size() ? names[index] : "unknown";
}

std::string Describe(Cause causes) {
  if (causes == Cause::kNone) return "none";
  std::string names;
  for (uint32_t bits = uint32_t(causes); bits; bits &= bits - 1) {
    if (!names.empty()) names += ',';
    names += Name(Primary(Cause(bits)));
  }
  return names;
}

std::optional<uint64_t> Stream::last_submitted() const {
  return last_ ? std::optional(last_->id) : std::nullopt;
}

Decision Stream::Prepare(const FrameFacts& frame) {
  Decision decision;
  decision.last_submitted = last_submitted();
  decision.awaiting_acknowledgement = pending_.has_value();

  causes_ |= frame.invalidations;
  if (paused_ && frame.paused != *paused_) causes_ |= frame.paused ? Cause::kPause : Cause::kResume;
  paused_ = frame.paused;
  auto availability = frame.availability;
  // Compare with the frame awaiting submission so its own changes are not
  // counted a second time. A failed acknowledgement restores its causes.
  const Accepted* previous = pending_ ? &pending_->frame : last_ ? &*last_ : nullptr;
  if (previous) {
    causes_ |= Changed(frame.config, previous->config);
    if (availability == Availability::kUsable && (frame.id == previous->id || (last_ && frame.id == last_->id))) {
      availability = Availability::kHeld;
    }
    if (availability != Availability::kHeld &&
        (frame.id < previous->id || (frame.id > previous->id && frame.id - previous->id > 1))) {
      causes_ |= Cause::kGap;
    }
  } else {
    causes_ |= Cause::kFirstUse;
  }

  if (availability == Availability::kHeld) causes_ |= Cause::kHeld;
  if (availability == Availability::kSkipped) causes_ |= Cause::kGap;
  if (availability == Availability::kMissingGuides) causes_ |= Cause::kMissingGuides;
  const auto invalidations = Cause(uint32_t(causes_) & ~uint32_t(Cause::kHeld));
  decision.causes = causes_;
  decision.primary = Primary(invalidations);
  if (decision.primary == Cause::kNone && availability == Availability::kHeld) decision.primary = Cause::kHeld;
  if (pending_ || availability != Availability::kUsable) return decision;

  decision.mode = Mode::kContinue;
  if (invalidations != Cause::kNone) decision.mode = HasCause(causes_, kClear) ? Mode::kClearAndRestart : Mode::kRestart;
  decision.new_instance = HasCause(causes_, kReplaceInstance);
  decision.owner_ = this;
  decision.ticket_ = next_ticket_++;
  pending_ = Pending{{frame.id, frame.config}, decision.ticket_, causes_};
  causes_ = Cause::kNone;
  return decision;
}

bool Stream::Complete(const Decision& decision, Completion completion) {
  if (!pending_ || decision.owner_ != this || decision.ticket_ != pending_->ticket) return false;
  if (completion != Completion::kSubmitted) causes_ |= pending_->causes;
  switch (completion) {
    case Completion::kSubmitted:
      last_ = pending_->frame;
      break;
    case Completion::kSkipped: causes_ |= Cause::kGap; break;
    case Completion::kRecordFailed: causes_ |= Cause::kRecordFailed; break;
    case Completion::kDiscarded: causes_ |= Cause::kDiscarded; break;
  }
  pending_.reset();
  return true;
}

}  // namespace mcla::gpu::denoiser_history
