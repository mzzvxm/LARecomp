#include "latency_frame_ids.h"

namespace mcla::gpu::latency {

bool FrameIds::Attach(bool new_context) {
  std::lock_guard lock(mutex_);
  if (attached_ || in_flight_ != 0) return false;
  if (new_context) needs_reset_ = false;
  attached_ = true;
  return true;
}

void FrameIds::Detach() {
  std::lock_guard lock(mutex_);
  attached_ = false;
  frames_.clear();
  awaiting_handover_ = 0;
}

bool FrameIds::Quiesced() const {
  std::lock_guard lock(mutex_);
  if (attached_) return false;
  return in_flight_ == 0;
}

std::size_t FrameIds::HeldCount() const {
  std::lock_guard lock(mutex_);
  return frames_.size();
}

bool FrameIds::NeedsReset() const {
  std::lock_guard lock(mutex_);
  return needs_reset_;
}

bool FrameIds::ReadyToReset() const {
  std::lock_guard lock(mutex_);
  return attached_ && needs_reset_ && frames_.empty() && in_flight_ == 0;
}

bool FrameIds::TestNearWrap() {
  std::lock_guard lock(mutex_);
  if (attached_ || in_flight_) return false;
  test_near_wrap_ = true;
  return true;
}

FrameId FrameIds::Start(uint32_t epoch, uint64_t game_frame) {
  std::lock_guard lock(mutex_);
  if (!attached_ || needs_reset_ || last_ == UINT64_MAX) return {};
  if (test_near_wrap_) {
    if (last_ < uint64_t{kXellLastFrameId} - 120) last_ = uint64_t{kXellLastFrameId} - 120;
    test_near_wrap_ = false;
  }
  if (epoch != epoch_) {
    frames_.clear();
    epoch_ = epoch;
  }
  frames_.erase(awaiting_handover_);
  const FrameId id{last_ + 1, epoch, game_frame};
  frames_.try_emplace(id.value);
  last_ = id.value;
  awaiting_handover_ = id.value;
  needs_reset_ = XellFrameId(id) == kXellLastFrameId;
  return id;
}

void FrameIds::Discard(FrameId id) {
  std::lock_guard lock(mutex_);
  if (id.epoch == epoch_) frames_.erase(id.value);
}

bool FrameIds::Begin(FrameId id, uint32_t epoch, FramePhase phase) {
  std::lock_guard lock(mutex_);
  if (!attached_ || id.epoch != epoch || epoch != epoch_) return false;
  const auto frame = frames_.find(id.value);
  if (frame == frames_.end() || frame->second.busy || frame->second.next != phase) return false;
  frame->second.busy = true;
  ++in_flight_;
  return true;
}

void FrameIds::Complete(FrameId id, bool success) {
  std::lock_guard lock(mutex_);
  --in_flight_;
  const auto frame = frames_.find(id.value);
  // Detach, discard or a reducer change may have retired this frame during the call.
  if (frame == frames_.end()) return;
  auto& state = frame->second;
  if (!success || state.next == FramePhase::kPresentEnd) {
    frames_.erase(frame);
    return;
  }
  if (state.next == FramePhase::kSimulationEnd && awaiting_handover_ == id.value) {
    awaiting_handover_ = 0;
  }
  state.next = static_cast<FramePhase>(static_cast<uint8_t>(state.next) + 1);
  state.busy = false;
}

}  // namespace mcla::gpu::latency
