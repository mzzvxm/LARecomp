#include "denoiser_readback.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string_view>
#include <thread>

#include <rex/logging/log_category.h>

#include "backend.h"
#include "denoiser_bounce_guides.h"
#include "denoiser_capture_room.h"
#include "device.h"
#include "host_passes.h"
#include "mc_engine/cinematic/capture_core.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "renderer.h"

namespace mcla::gpu::denoiser_capture {
namespace {

constexpr size_t kCpuBudget = 512u << 20;
constexpr size_t kMaxReadback = 256u << 20;
constexpr uint32_t kMaxInFlight = kFramesInFlight + 1;

size_t Align(size_t size, size_t alignment) {
  return (size + alignment - 1) & ~(alignment - 1);
}

}  // namespace

struct Readback::Worker {
  explicit Worker(std::shared_ptr<const TakeSpec> spec, DeviceInfo device)
      : thread([this, spec = std::move(spec), device = std::move(device)] { Run(*spec, device); }) {}

  ~Worker() {
    Abort();
    thread.join();
  }

  WriterRoom RoomLocked(size_t bytes) const {
    if (done || aborted) return WriterRoom::kStopped;
    return space_checked && HasWriterRoom(queued_bytes, bytes, kCpuBudget) ? WriterRoom::kReady : WriterRoom::kBusy;
  }

  WriterRoom Room(size_t bytes) {
    std::lock_guard lock(mutex);
    return RoomLocked(bytes);
  }

  void WaitUntil(size_t bytes, CaptureClock::time_point deadline) {
    std::unique_lock lock(mutex);
    wake.wait_until(lock, deadline, [&] { return RoomLocked(bytes) != WriterRoom::kBusy; });
  }

  void SetFirstFrameBytes(uintmax_t bytes) {
    std::lock_guard lock(mutex);
    if (first_frame_bytes) return;
    first_frame_bytes = bytes;
    wake.notify_all();
  }

  bool Enqueue(Frame frame, size_t bytes) {
    std::lock_guard lock(mutex);
    if (RoomLocked(bytes) != WriterRoom::kReady) return false;
    queued_bytes += bytes;
    frames.emplace_back(std::move(frame), bytes);
    wake.notify_all();
    return true;
  }

  void Abort() {
    {
      std::lock_guard lock(mutex);
      // Once the last complete readback is queued, let a normal shutdown finish writing it.
      if (!complete) aborted = true;
    }
    wake.notify_all();
  }

  void Seal(uint32_t waits, CaptureClock::duration elapsed) {
    {
      std::lock_guard lock(mutex);
      wait_count = waits;
      wait_elapsed = elapsed;
      complete = true;
    }
    wake.notify_all();
  }

  bool Done() {
    std::lock_guard lock(mutex);
    return done;
  }

  bool Failed() {
    std::lock_guard lock(mutex);
    return failed;
  }

  // The writer and render thread can discover failures at the same time.
  // The first reason stops the take and is the only one reported.
  void Fail(std::string_view reason) {
    {
      std::lock_guard lock(mutex);
      if (failed) return;
      failed = true;
      aborted = true;
      REXLOG_ERROR("[denoiser capture] {}", reason);
    }
    wake.notify_all();
  }

  void Run(const TakeSpec& spec, const DeviceInfo& device) {
    try {
      Write(spec, device);
    } catch (const std::exception& error) {
      Fail(error.what());
    }
    decltype(frames) dropped;
    {
      std::lock_guard lock(mutex);
      dropped.swap(frames);
      queued_bytes = 0;
      aborted = true;
    }
    dropped.clear();
    {
      std::lock_guard lock(mutex);
      done = true;
    }
    wake.notify_all();
  }

  void Write(const TakeSpec& spec, const DeviceInfo& device) {
    TakeWriter writer;
    if (!writer.Open(spec, device)) {
      Fail(writer.error());
      return;
    }
    {
      std::unique_lock lock(mutex);
      wake.wait(lock, [&] { return aborted || first_frame_bytes.has_value(); });
      if (aborted) return;
      const auto bytes = *first_frame_bytes;
      lock.unlock();
      if (!writer.CheckSpace(bytes)) {
        Fail(writer.error());
        return;
      }
      lock.lock();
      space_checked = true;
      wake.notify_all();
    }
    for (;;) {
      std::unique_lock lock(mutex);
      wake.wait(lock, [&] { return aborted || complete || !frames.empty(); });
      if (aborted) return;
      if (frames.empty()) break;
      auto [frame, bytes] = std::move(frames.front());
      frames.pop_front();
      lock.unlock();
      if (!writer.Append(frame)) {
        Fail(writer.error());
        return;
      }
      frame.effects.clear();
      lock.lock();
      queued_bytes -= bytes;
      wake.notify_all();
    }
    if (writer.Finish()) {
      REXLOG_INFO("[denoiser capture] published {} consecutive frames in {:.3f} s ({} waits, {:.3f} s total)",
                  spec.frame_count, std::chrono::duration<double>(CaptureClock::now() - started).count(),
                  wait_count, std::chrono::duration<double>(wait_elapsed).count());
    } else {
      Fail(writer.error());
    }
  }

  std::mutex mutex;
  std::condition_variable wake;
  std::deque<std::pair<Frame, size_t>> frames;
  size_t queued_bytes = 0;
  std::optional<uintmax_t> first_frame_bytes;
  bool space_checked = false;
  bool aborted = false;
  bool complete = false;
  bool done = false;
  bool failed = false;
  uint32_t wait_count = 0;
  CaptureClock::duration wait_elapsed{};
  const CaptureClock::time_point started = CaptureClock::now();
  std::thread thread;
};

Readback::Readback(Device& device, FrameRing& frames) : device_(device), frames_(frames) {}
Readback::~Readback() { frames_.Retire(std::move(guide_pass_)); }

bool Readback::Active(const std::shared_ptr<const TakeSpec>& spec) {
  Poll();
  if (!spec || spec == rejected_spec_) return false;
  if (spec != spec_) {
    const bool writer_busy = worker_ && !worker_->Done();
    if (writer_busy || !pending_.empty() || recording_.work) {
      rejected_spec_ = spec;
      REXLOG_ERROR("[denoiser capture] {}", writer_busy
          ? "could not start the take while the previous writer was still active"
          : "could not start the take while the previous GPU readbacks were still pending");
      return false;
    }
    worker_.reset();
    spec_ = spec;
    rejected_spec_.reset();
    last_camera_.reset();
    last_guide_view_.reset();
    presented_ = 0;
    wait_count_ = 0;
    wait_elapsed_ = {};
    failed_ = false;
    const auto& desc = device_.description();
    try {
      worker_ = std::make_unique<Worker>(spec, DeviceInfo{BackendName(), desc.name, std::to_string(desc.driverVersion)});
    } catch (const std::exception&) {
      Fail("could not start the writer");
    }
  }
  return !failed_ && presented_ < spec_->frame_count && worker_ && !worker_->Done();
}

void Readback::RecordBounce(plume::RenderCommandList& list, Frame frame, Effect effect,
                            const std::array<const HostImage*, 5>& images, GuideView view) {
  // Present knows whether this frame belongs to the take. A missing image
  // only fails the take when it leaves a required tagged frame unrecorded.
  if (!images.back()->texture) return;
  if (!guide_pass_) guide_pass_ = std::make_unique<BounceGuidePass>(device_);
  effect.guides = GuideFrame{view, last_guide_view_.value_or(view)};
  if (!guide_pass_->Record(list, frames_, *effect.guides, *images[1], *images[2])) {
    Fail("could not record the bounce guides");
    return;
  }
  const auto& types = BounceGuidePass::PlaneTypes();
  std::array<const HostImage*, 8> planes;
  std::ranges::copy(images, planes.begin());
  for (size_t i = 0; i < types.size(); ++i) {
    effect.planes.push_back({&types[i], effect.resource, effect.valid});
    planes[images.size() + i] = &guide_pass_->images()[i];
  }
  Record(list, std::move(frame), std::move(effect), planes);
}

bool Readback::WaitForRoom(size_t bytes) {
  const auto result = WaitForWriterRoom(
      [&] {
        if (Renderer::ShuttingDown() || device_.IsLost() || mc::cinematic::DenoiserInputCaptureSpec() != spec_) {
          Fail("capture stopped before the next readback could be recorded");
          return WriterRoom::kStopped;
        }
        Poll();
        return failed_ ? WriterRoom::kStopped : worker_->Room(reserved_bytes_ + bytes);
      },
      [&](CaptureClock::time_point deadline) { worker_->WaitUntil(reserved_bytes_ + bytes, deadline); },
      CaptureClock::now);
  if (result.waited) {
    ++wait_count_;
    wait_elapsed_ += result.elapsed;
  }
  if (result.room == WriterRoom::kTimedOut) Fail("the writer did not make room within 10 seconds");
  return result.room == WriterRoom::kReady;
}

void Readback::Record(plume::RenderCommandList& list, Frame frame, Effect effect,
                      std::span<const HostImage* const> images) {
  if (failed_ || !worker_ || worker_->Done() || presented_ >= spec_->frame_count) return;
  if (pending_.size() >= kMaxInFlight || images.size() != effect.planes.size()) {
    Fail("GPU readback could not keep up or the plane list was incomplete");
    return;
  }
  size_t end = 0;
  uintmax_t payload_bytes = 0;
  for (size_t i = 0; i < images.size(); ++i) {
    Plane& plane = effect.planes[i];
    const HostImage* image = images[i];
    if (!image || !image->texture || image->samples != 1 || !plane.type ||
        !plane.source.width || !plane.source.height ||
        uint64_t(plane.source.x) + plane.source.width > image->width ||
        uint64_t(plane.source.y) + plane.source.height > image->height ||
        plume::RenderFormatSize(image->format) != plane.type->pixel_bytes) {
      Fail("a capture plane did not match its source image");
      return;
    }
    plane.pitch = uint32_t(Align(size_t(plane.source.width) * plane.type->pixel_bytes, 256));
    plane.offset = Align(end, 512);
    end = plane.offset + size_t(plane.pitch) * plane.source.height;
    payload_bytes += uintmax_t(plane.source.width) * plane.type->pixel_bytes * plane.source.height;
  }
  if (!end || end > kMaxReadback || end > kCpuBudget - recording_.bytes) {
    Fail("the readback exceeded its memory budget");
    return;
  }
  if (!presented_) worker_->SetFirstFrameBytes(payload_bytes);
  // Every accepted readback has room set aside for its eventual CPU copy.
  // Poll can transfer it to the writer even when the picture take has ended.
  if (!WaitForRoom(end)) return;
  if (!recording_.work) {
    recording_.work = frames_.TrackWork();
    if (!recording_.work) {
      Fail("could not track the capture's frame submission");
      return;
    }
    recording_.frame = std::move(frame);
  } else if (recording_.frame.id != frame.id ||
             std::ranges::any_of(recording_.frame.effects, [&](const Effect& item) { return item.id == effect.id; })) {
    Fail("more than one copy of an effect arrived for a render frame");
    return;
  }
  Copy copy;
  const auto reused = std::ranges::find(free_, end, &Copy::bytes);
  if (reused != free_.end()) {
    copy = std::move(*reused);
    free_.erase(reused);
  } else {
    copy = {device_.CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(end), "denoiser input readback"), end};
  }
  if (!copy.buffer) {
    Fail("could not allocate the GPU readback buffer");
    return;
  }

  auto* destination = copy.buffer.get();
  recording_.copies.push_back(std::move(copy));
  recording_.bytes += end;
  reserved_bytes_ += end;
  recording_.frame.effects.push_back(std::move(effect));
  const auto& planes = recording_.frame.effects.back().planes;
  using Layout = plume::RenderTextureLayout;
  for (size_t i = 0; i < images.size(); ++i) {
    const auto& image = *images[i];
    const Plane& plane = planes[i];
    const Rect r = plane.source;
    const plume::RenderBox box(r.x, r.y, r.x + r.width, r.y + r.height);
    list.barriers(plume::RenderBarrierStage::COPY, plume::RenderTextureBarrier{image.texture.get(), Layout::COPY_SOURCE});
    list.copyTextureRegion(
        plume::RenderTextureCopyLocation::PlacedFootprint(destination, image.format, plane.source.width,
            plane.source.height, 1, plane.pitch / plane.type->pixel_bytes, plane.offset),
        plume::RenderTextureCopyLocation::Subresource(image.texture.get()), 0, 0, 0, &box);
    list.barriers(plume::RenderBarrierStage::GRAPHICS_AND_COMPUTE,
                  plume::RenderTextureBarrier{image.texture.get(), image.layout});
  }
}

void Readback::Present(uint64_t tag, const std::shared_ptr<const TakeSpec>& active) {
  if (!Active(active)) {
    if (spec_ && active != spec_ && presented_ < spec_->frame_count) Fail("the picture take ended early");
    Recycle(recording_);
    return;
  }
  namespace tags = mc::cinematic::capture;
  const uint64_t update = tag & tags::kTagUpdateMask;
  const auto decision = DecidePresentedFrame((tag & tags::kTagCapture) != 0, update,
      spec_->first_update, presented_, recording_.work && !recording_.frame.effects.empty());
  if (decision != PresentedFrame::kAccept) {
    if (decision == PresentedFrame::kMissing) Fail("a tagged frame did not run its per-pixel capture");
    Recycle(recording_);
    return;
  }
  recording_.frame.update = update;
  recording_.frame.previous_camera = last_camera_;
  last_camera_ = recording_.frame.camera;
  const auto& guides = recording_.frame.effects.front().guides;
  if (guides) last_guide_view_ = guides->current;
  REXLOG_INFO("[denoiser capture] {} trace frame {} update {}",
              recording_.frame.effects.front().id, recording_.frame.id, update);
  pending_.push_back(std::move(recording_));
  recording_ = {};
  ++presented_;
}

void Readback::Recycle(Pending& pending) {
  reserved_bytes_ -= pending.bytes;
  for (auto& copy : pending.copies) {
    if (FrameWorkCompleted(pending.work)) {
      if (!failed_ && free_.size() < kMaxInFlight) free_.push_back(std::move(copy));
    } else {
      frames_.Retire(std::move(copy.buffer));
    }
  }
  pending = {};
}

void Readback::Poll() {
  if (!worker_) return;
  if (!failed_ && worker_->Failed()) {
    failed_ = true;
    free_.clear();
  }
  while (!pending_.empty() && FrameWorkSettled(pending_.front().work)) {
    Pending& pending = pending_.front();
    if (!failed_) {
      if (!FrameWorkCompleted(pending.work)) {
        Fail("capture GPU work was discarded");
      } else {
        try {
          for (size_t i = 0; i < pending.copies.size(); ++i) {
            const Copy& copy = pending.copies[i];
            auto& pixels = pending.frame.effects[i].pixels;
            pixels.resize(copy.bytes);
            const plume::RenderRange read{0, copy.bytes};
            const plume::RenderRange no_write{0, 0};
            const void* data = copy.buffer->map(0, &read);
            if (!data) {
              Fail("could not map the completed GPU readback");
              break;
            }
            std::memcpy(pixels.data(), data, copy.bytes);
            copy.buffer->unmap(0, &no_write);
          }
          if (!failed_ && !worker_->Enqueue(std::move(pending.frame), pending.bytes)) Fail("the writer stopped accepting frames");
        } catch (const std::exception&) {
          Fail("could not reserve CPU capture memory");
        }
      }
    }
    Recycle(pending);
    pending_.pop_front();
    if (pending_.empty() && presented_ == spec_->frame_count && !failed_) {
      worker_->Seal(wait_count_, wait_elapsed_);
      free_.clear();
    }
  }
}

void Readback::Fail(const char* why) {
  if (failed_) return;
  failed_ = true;
  if (worker_) {
    worker_->Fail(why);
  } else {
    REXLOG_ERROR("[denoiser capture] {}", why);
  }
  free_.clear();
}

bool Readback::Idle() const {
  return pending_.empty() && !recording_.work && (!worker_ || worker_->Done());
}

void Readback::Shutdown() {
  Poll();
  if (spec_ && (presented_ < spec_->frame_count || !pending_.empty())) Fail("renderer shut down before the take completed");
  worker_.reset();
  free_.clear();
  pending_.clear();
  recording_ = {};
  reserved_bytes_ = 0;
}

}  // namespace mcla::gpu::denoiser_capture
