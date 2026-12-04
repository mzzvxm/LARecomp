#include "denoiser_readback.h"

#include "denoiser_bounce_guides.h"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string_view>
#include <thread>

#include <rex/logging/log_category.h>

#include "backend.h"
#include "device.h"
#include "host_passes.h"
#include "mc_engine/cinematic/capture_core.h"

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

  bool Room(size_t bytes) {
    std::lock_guard lock(mutex);
    return !done && !aborted && bytes <= kCpuBudget - queued_bytes;
  }

  bool Enqueue(Frame frame, size_t bytes) {
    std::lock_guard lock(mutex);
    if (done || aborted || bytes > kCpuBudget - queued_bytes) return false;
    queued_bytes += bytes;
    frames.emplace_back(std::move(frame), bytes);
    wake.notify_one();
    return true;
  }

  void Abort() {
    {
      std::lock_guard lock(mutex);
      // Once the last complete readback is queued, let a normal shutdown finish writing it.
      if (!complete) aborted = true;
    }
    wake.notify_one();
  }

  void Seal() {
    {
      std::lock_guard lock(mutex);
      complete = true;
    }
    wake.notify_one();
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
    wake.notify_one();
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
  }

  void Write(const TakeSpec& spec, const DeviceInfo& device) {
    TakeWriter writer;
    if (!writer.Open(spec, device)) {
      Fail(writer.error());
      return;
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
    }
    if (writer.Finish()) {
      REXLOG_INFO("[denoiser capture] published {} consecutive frames", spec.frame_count);
    } else {
      Fail(writer.error());
    }
  }

  std::mutex mutex;
  std::condition_variable wake;
  std::deque<std::pair<Frame, size_t>> frames;
  size_t queued_bytes = 0;
  bool aborted = false;
  bool complete = false;
  bool done = false;
  bool failed = false;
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
                            const std::array<const HostImage*, 4>& images, GuideView view) {
  if (!guide_pass_) guide_pass_ = std::make_unique<BounceGuidePass>(device_);
  effect.guides = GuideFrame{view, last_guide_view_.value_or(view)};
  if (!guide_pass_->Record(list, frames_, *effect.guides, *images[1], *images[2])) {
    Fail("could not record the bounce guides");
    return;
  }
  const auto& types = BounceGuidePass::PlaneTypes();
  std::array<const HostImage*, 7> planes{images[0], images[1], images[2], images[3]};
  for (size_t i = 0; i < types.size(); ++i) {
    effect.planes.push_back({&types[i], effect.resource, effect.valid});
    planes[images.size() + i] = &guide_pass_->images()[i];
  }
  Record(list, std::move(frame), std::move(effect), planes);
}

void Readback::Record(plume::RenderCommandList& list, Frame frame, Effect effect,
                      std::span<const HostImage* const> images) {
  if (failed_ || !worker_ || worker_->Done() || presented_ >= spec_->frame_count) return;
  if (pending_.size() >= kMaxInFlight || images.size() != effect.planes.size()) {
    Fail("GPU readback could not keep up or the plane list was incomplete");
    return;
  }
  size_t end = 0;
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
  }
  if (!end || end > kMaxReadback || !worker_->Room(end)) {
    Fail("the readback or writer exceeded its memory budget");
    return;
  }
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
  if (!(tag & tags::kTagCapture) || update < spec_->first_update) {
    Recycle(recording_);
    return;
  }
  if (update - spec_->first_update != presented_ || !recording_.work || recording_.frame.effects.empty()) {
    Fail("a tagged frame did not run its per-pixel capture");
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
    size_t bytes = 0;
    for (const auto& copy : pending.copies) bytes += copy.bytes;
    if (!failed_) {
      if (!FrameWorkCompleted(pending.work) || !worker_->Room(bytes)) {
        Fail("capture GPU work was discarded or the writer fell behind");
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
          if (!failed_ && !worker_->Enqueue(std::move(pending.frame), bytes)) Fail("the writer stopped accepting frames");
        } catch (const std::exception&) {
          Fail("could not reserve CPU capture memory");
        }
      }
    }
    Recycle(pending);
    pending_.pop_front();
    if (pending_.empty() && presented_ == spec_->frame_count && !failed_) {
      worker_->Seal();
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
}

}  // namespace mcla::gpu::denoiser_capture
