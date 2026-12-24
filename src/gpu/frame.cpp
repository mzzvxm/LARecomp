// MCLA GPU renderer -- frames in flight and retirement. See frame.h.

#include "frame.h"

#include <algorithm>

#include <rex/logging/log_category.h>

#include "device.h"
#include "hitch.h"
#include "thread_load.h"
#if defined(LARECOMP_GPU_HAS_METAL)
#include "settings/larecomp_settings.h"
#include "gpu.h"
#endif

namespace mcla::gpu {

FrameRing::~FrameRing() {
  Shutdown();
}

bool FrameRing::Initialize(Device& device) {
  if (device_) {
    return true;
  }
  plume::RenderDevice* dev = device.device();
  plume::RenderCommandQueue* queue = device.queue();
  if (!dev || !queue) {
    REXLOG_ERROR("[gpu] frame ring: no device");
    return false;
  }
  const auto fail = [&](const char* what) {
    REXLOG_ERROR("[gpu] frame ring: could not create {}", what);
    for (Slot& t : slots_) {
      t = Slot{};
    }
    idle_list_.reset();
    idle_fence_.reset();
    return false;
  };
  for (uint32_t i = 0; i < kFramesInFlight; ++i) {
    Slot& s = slots_[i];
    // Each list owns its allocator/pool, so a slot's begin() resets only its
    // own memory, and only after Advance() waited for the slot's fence. More
    // lists are created when a frame flushes batches (OpenNextList).
    s.lists.push_back(queue->createCommandList());
    s.fence = dev->createCommandFence();
    s.acquire = dev->createCommandSemaphore();
    if (!s.lists.back() || !s.fence || !s.acquire) {
      return fail("the objects of a frame slot");
    }
    if (device.crash_diagnostics()) {
      backend::NameCrashList(s.lists.back().get(), i, 0);
    }
  }
  idle_list_ = queue->createCommandList();
  idle_fence_ = dev->createCommandFence();
  if (!idle_list_ || !idle_fence_) {
    return fail("the idle list and fence");
  }
  device_ = &device;
  slot_ = 0;
  open_ = false;
  return true;
}

void FrameRing::Shutdown() {
  if (!device_) {
    return;
  }
  if (open_) {
    Abandon();
  }
  WaitIdle();
  ReleaseAll();
  for (Slot& s : slots_) {
    s = Slot{};
  }
  idle_list_.reset();
  idle_fence_.reset();
  device_ = nullptr;
}

plume::RenderCommandList* FrameRing::OpenNextList() {
  Slot& s = slots_[slot_];
  if (s.next_list == s.lists.size()) {
    std::unique_ptr<plume::RenderCommandList> list = device_->queue()->createCommandList();
    if (!list) {
      REXLOG_ERROR("[gpu] frame ring: could not create batch list {} of slot {}", s.next_list,
                   slot_);
      return nullptr;
    }
    if (device_->crash_diagnostics()) {
      backend::NameCrashList(list.get(), slot_, s.next_list);
    }
    s.lists.push_back(std::move(list));
  }
  plume::RenderCommandList* list = s.lists[s.next_list].get();
  list->begin();
  ++s.next_list;
  open_ = true;
  return list;
}

plume::RenderCommandList* FrameRing::Begin() {
  if (!device_ || device_->IsLost()) {
    return nullptr;
  }
  if (open_) {
    return list();
  }
  slots_[slot_].next_list = 0;
#if defined(LARECOMP_GPU_HAS_METAL)
  const bool csv = larecomp::settings::mcla_gpu_metal_frame_log.Get();
  const bool feedback = MetalFxAutoFpsLimit(0) > 0;
  slots_[slot_].metal_log = csv || feedback ? metal_frame_log::Begin(csv, feedback) : nullptr;
#endif
  return OpenNextList();
}

FrameWork FrameRing::TrackWork() {
  if (!open_) return {};
  if (!recording_work_) recording_work_ = std::make_shared<FrameWorkStatus>(FrameWorkStatus::kRecording);
  return recording_work_;
}

plume::RenderCommandList* FrameRing::FlushBatch(plume::RenderCommandSemaphore* signal) {
  if (!open_) {
    return nullptr;
  }
  if (device_->CheckLost("batch flush")) {
    Abandon();
    return nullptr;
  }
  Slot& s = slots_[slot_];
  plume::RenderCommandList* current = s.lists[s.next_list - 1].get();
  current->end();
#if defined(LARECOMP_GPU_HAS_METAL)
  metal_frame_log::Command(s.metal_log, current);
#endif
  open_ = false;
  const plume::RenderCommandList* lists[] = {current};
  device_->queue()->executeCommandLists(lists, 1, nullptr, 0, &signal, signal ? 1 : 0, nullptr);
  ++batch_flushes_;
  // Plume's Vulkan submit prints a failure and returns nothing: the status of the device, asked
  // right after, is what says this submit was the call that met the loss.
  if (!device_->CheckLost("after batch flush")) {
    if (auto* next = OpenNextList()) return next;
    // The batches already queued still name their resources.
    WaitIdle();
  }
  if (recording_work_) *recording_work_ = FrameWorkStatus::kDiscarded;
  recording_work_.reset();
  return nullptr;
}

bool FrameRing::Submit(plume::RenderCommandSemaphore** waits, uint32_t wait_count,
                       plume::RenderCommandSemaphore** signals, uint32_t signal_count) {
  if (!open_) {
    return false;
  }
  Slot& s = slots_[slot_];
  if (device_->CheckLost("frame submit")) {
    Abandon();
    return false;
  }
  plume::RenderCommandList* current = s.lists[s.next_list - 1].get();
  current->end();
#if defined(LARECOMP_GPU_HAS_METAL)
  metal_frame_log::Command(s.metal_log, current);
  metal_frame_log::Close(s.metal_log);
#endif
  open_ = false;
  const plume::RenderCommandList* lists[] = {current};
  device_->queue()->executeCommandLists(lists, 1, waits, wait_count, signals, signal_count,
                                        s.fence.get());
  s.submitted = true;
  s.serial = next_serial_++;
  device_->MaybeForceRemoval();
  // As in FlushBatch: a loss met by this very submit. False is the answer the callers already
  // handle for a loss noticed before it (nothing presented, the slot's fence is never waited).
  const bool submitted = !device_->CheckLost("after frame submit");
  s.work = std::move(recording_work_);
  if (s.work) *s.work = submitted ? FrameWorkStatus::kSubmitted : FrameWorkStatus::kDiscarded;
  return submitted;
}

void FrameRing::Abandon() {
  if (!open_) {
    return;
  }
  Slot& s = slots_[slot_];
  s.lists[s.next_list - 1]->end();
#if defined(LARECOMP_GPU_HAS_METAL)
  metal_frame_log::Close(s.metal_log);
#endif
  open_ = false;
  if (s.next_list > 1 && !device_->IsLost()) {
    // Batches of this frame already run without a fence: nothing may reset
    // their lists before they are done. Rare (a frame cut short), so the
    // simplest proof is enough: wait for the queue to drain.
    WaitIdle();
  }
  if (recording_work_) *recording_work_ = FrameWorkStatus::kDiscarded;
  recording_work_.reset();
}

void FrameRing::WaitSlot(Slot& slot) {
  if (!slot.submitted) {
    return;
  }
  // A removed device never signals: waiting would hang the render thread
  // forever (reblue and reeot skip the drain for the same reason).
  auto* queue = device_ ? device_->queue() : nullptr;
  bool completed = false;
  if (queue && !device_->CheckLost("fence wait")) {
    const ScopedGpuWait wait;
    {
      const ScopedGpuWaitDetail detail(GpuWaitKind::kFrameFence);
      queue->waitForCommandFence(slot.fence.get());
    }
    // A wait that met the loss returned without the work being done (Vulkan: VK_ERROR_DEVICE_LOST,
    // printed by Plume and otherwise silent): the submissions are not complete.
    if (!device_->CheckLost("after fence wait")) {
      completed_serial_ = std::max(completed_serial_, slot.serial);
      completed = true;
    }
  }
  if (slot.work) *slot.work = completed ? FrameWorkStatus::kComplete : FrameWorkStatus::kDiscarded;
  slot.work.reset();
  slot.submitted = false;
}

void FrameRing::Advance() {
  if (!device_) {
    return;
  }
  if (open_) {
    // A list left open across a frame boundary would be reset under its own
    // commands by the slot's next Begin(). Nothing reaches here legitimately.
    REXLOG_ERROR("[gpu] frame ring: advancing past an open command list; abandoning it");
    Abandon();
  }
  slot_ = (slot_ + 1) % kFramesInFlight;
  WaitSlot(slots_[slot_]);
  ReleaseCompleted();
}

void FrameRing::WaitPreviousFrame() {
  if (!device_) {
    return;
  }
  // Every submission before the previous frame's is complete already (Advance waited for the slot
  // this frame records into), and what the open list recorded so far names only objects retired
  // with a later serial, which ReleaseCompleted leaves alone.
  Slot& previous = slots_[(slot_ + kFramesInFlight - 1) % kFramesInFlight];
  if (!previous.submitted) {
    return;
  }
  WaitSlot(previous);
  ReleaseCompleted();
}

void FrameRing::WaitIdle() {
  if (!device_) {
    return;
  }
  auto* queue = device_->queue();
  if (queue && !device_->CheckLost("idle wait")) {
    // A slot fence covers its command lists, not what the queue runs after
    // them: the swap chain's present (and on D3D12 the wait on the render
    // semaphore before it) is queued after the frame's fence. Releasing back
    // buffers on the strength of the frame fences alone is what the D3D12
    // debug layer caught as CORRUPTION ("referenced by GPU operations
    // in-flight", 06/10, swap chain resize). An empty submission with a fence
    // of its own, after everything queued so far, closes that gap whether or
    // not a frame's list is open; waiting for it proves the queue idle.
    idle_list_->begin();
    idle_list_->end();
    const plume::RenderCommandList* lists[] = {idle_list_.get()};
    queue->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, idle_fence_.get());
    if (!device_->CheckLost("after idle submit")) {
      const ScopedGpuWait wait;
      {
        const ScopedGpuWaitDetail detail(GpuWaitKind::kFrameFence);
        queue->waitForCommandFence(idle_fence_.get());
      }
      // Every serial handed out so far belongs to a submission before the idle
      // one, so all of them are complete -- unless the wait met the loss.
      if (!device_->CheckLost("after idle wait")) {
        completed_serial_ = next_serial_ - 1;
      }
    }
  }
  // The slot fences are waited as well, although the idle wait proved them
  // complete: a Plume fence is consumed by its wait. On D3D12 it is an
  // auto-reset event armed by the submission that stays signalled until a wait
  // takes it, so dropping the submission (clearing `submitted` alone) left it
  // signalled and the slot's next wait returned at once -- one submission
  // early, from then on. Its lists were reset and its upload memory reused
  // while the GPU still ran them: "ID3D12CommandAllocator::Reset ... before
  // previous executions ... have completed", then DXGI_ERROR_DEVICE_HUNG a
  // frame after a window resize whenever the GPU is the bottleneck (17/10, 3x).
  // On Vulkan the VkFence stayed signalled and was submitted again, which is
  // invalid, with the same early wait. Nothing blocks here, the queue being
  // idle; with the device lost WaitSlot skips the wait.
  for (Slot& s : slots_) {
    WaitSlot(s);
  }
  if (device_->IsLost() || !open_) {
    // Every submission is complete (or, with the device lost, will never run)
    // and no recorded-but-unsubmitted commands exist, so nothing retired can be
    // referenced -- including objects tagged next_serial_, which no submission
    // carries yet.
    ReleaseAll();
    return;
  }
  // A list is open: what it already recorded may name objects retired after
  // the recording started. Those carry next_serial_ and wait for its submission.
  ReleaseCompleted();
}

void FrameRing::ReleaseCompleted() {
  // Retirements are appended with a non-decreasing serial, so the completed
  // ones are a prefix.
  if (retired_.empty() || retired_.front().serial > completed_serial_) {
    return;
  }
  const uint64_t start = cycles::Now();
  uint64_t count = 0;
  while (!retired_.empty() && retired_.front().serial <= completed_serial_) {
    retired_.pop_front();
    ++count;
  }
  hitch::Note(hitch::Event::kRetire, cycles::ToNs(cycles::Now() - start) / 1e6, 0, count);
}

void FrameRing::ReleaseAll() {
  if (retired_.empty()) return;
  const uint64_t start = cycles::Now();
  const size_t count = retired_.size();
  while (!retired_.empty()) {
    retired_.pop_front();
  }
  hitch::Note(hitch::Event::kRetire, cycles::ToNs(cycles::Now() - start) / 1e6, 0, count);
}

}  // namespace mcla::gpu
