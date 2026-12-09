#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace mcla::gpu::latency {

struct FrameId {
  uint64_t value = 0;
  uint32_t epoch = 0;
  uint64_t game_frame = 0;

  explicit operator bool() const { return value != 0; }
  bool operator==(const FrameId&) const = default;
};

// Keep SDK IDs within the positive signed 32-bit range, and replace the context before reuse.
constexpr uint32_t kXellLastFrameId = 0x7fffffffu;
constexpr uint32_t XellFrameId(FrameId id) {
  return id.value ? uint32_t((id.value - 1) % kXellLastFrameId + 1) : 0;
}

enum class FramePhase : uint8_t {
  kSleep,
  kSimulationStart,
  kInputSample,
  kSimulationEnd,
  kRenderSubmitStart,
  kRenderSubmitEnd,
  kPresentStart,
  kPresentEnd,
};

// The caller carries the token from the update's hand-over to the actual present.
// Abandoned packets and submissions must call Discard. Starting a new update
// retires the previous update if it never reached its hand-over (simulation end).
class FrameIds {
 public:
  explicit FrameIds(uint64_t last = 0) : last_(last) {}

  // Attach a context. Resuming the same one keeps any pending ID wrap.
  // Detach stops new calls immediately. Keep the context
  // and this tracker alive until Quiesced, then finish GPU work before destroying it.
  bool Attach(bool new_context = true);
  void Detach();
  // An attached tracker can still accept calls even when it holds no frames.
  bool Quiesced() const;
  std::size_t HeldCount() const;
  bool NeedsReset() const;
  bool ReadyToReset() const;
  bool TestNearWrap();

  FrameId Start(uint32_t epoch, uint64_t game_frame = 0);
  void Discard(FrameId id);

  // The callback runs without the bookkeeping lock. No later phase of this ID
  // can begin before it finishes. Failure retires the ID, even on unwind.
  template <typename Invoke>
  bool Advance(FrameId id, uint32_t epoch, FramePhase phase, Invoke&& invoke) {
    if (!Begin(id, epoch, phase)) return false;
    Call call{*this, id};
    call.success = invoke();
    return call.success;
  }

 private:
  struct Frame {
    FramePhase next = FramePhase::kSleep;
    bool busy = false;
  };

  struct Call {
    FrameIds& owner;
    FrameId id;
    bool success = false;
    ~Call() { owner.Complete(id, success); }
  };

  bool Begin(FrameId id, uint32_t epoch, FramePhase phase);
  void Complete(FrameId id, bool success);

  mutable std::mutex mutex_;
  std::unordered_map<uint64_t, Frame> frames_;
  uint64_t last_ = 0;
  uint64_t awaiting_handover_ = 0;
  uint32_t epoch_ = 0;
  std::size_t in_flight_ = 0;
  bool attached_ = false;
  bool needs_reset_ = false;
  bool test_near_wrap_ = false;
};

}  // namespace mcla::gpu::latency
