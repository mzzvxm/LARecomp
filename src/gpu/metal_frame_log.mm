#include "metal_frame_log.h"

#include <chrono>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <format>
#include <mutex>
#include <vector>

#include <plume_metal.h>
#include <rex/logging/log_category.h>
#include <unistd.h>

#include "metal_frame_log_rules.h"
#include "spdlog_console.h"

namespace mcla::gpu::metal_frame_log {
namespace {
int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Sink {
  std::mutex mutex;
  std::FILE* file = nullptr;
  int64_t previous_call = 0;
  uint32_t width = 0, height = 0;

  Sink() {
    const auto path = LarecompLogFolder() / std::format("metal-presents-{}.csv", getpid());
    file = std::fopen(path.string().c_str(), "w");
    if (file) std::fputs("ProcessID,SwapChainAddress,CPUStartQPC,FrameTime,PresentMode,DisplayedTime,CPUFrameTime,CPUBusy,GPUTime,FrameId,Generated,Hitch,Streaming,Resize,Shaders,GraphicsPipelines,ComputePipelines\n", file);
    else REXLOG_ERROR("[gpu] cannot open Metal frame log {}", path.string());
  }
  ~Sink() { if (file) std::fclose(file); }
};

std::shared_ptr<Sink> GetSink() {
  static auto sink = std::make_shared<Sink>();
  return sink;
}
}  // namespace

struct PresentState {
  std::weak_ptr<State> frame;
  int64_t call_ns = 0;
  double call_interval = 0;
  double copy_gpu_ms = 0;
  double displayed = 0;
  bool generated = false;
  bool accepted = false;
  bool resolved = false;
  bool reported = false;
  bool resize = false;
};

struct CopyState { std::atomic<double> ms{NAN}; };

struct State {
  std::mutex mutex;
  Frame timing;
  std::shared_ptr<Sink> sink = GetSink();
  std::vector<std::shared_ptr<PresentState>> presents;
  uint64_t id = 0, shaders = 0, graphics = 0, compute = 0;
  double work_ms = 0;
  bool hitch = false, streaming = false, resize = false;

  // Called with mutex held. Callbacks can arrive in either order.
  void Flush() {
    if (!timing.Ready()) return;
    const auto gpu = timing.GpuMs();
    for (const auto& p : presents) {
      if (p->reported || !p->resolved) continue;
      if (!p->accepted) { p->reported = true; continue; }
      if (!std::isfinite(p->displayed) || p->displayed <= 0) continue;
      std::lock_guard sink_lock(sink->mutex);
      if (sink->file) {
        std::fprintf(sink->file, "%d,metal,%lld,%.6f,Metal,%.9f,%.6f,%.6f,%.6f,%llu,%d,%d,%d,%d,%llu,%llu,%llu\n",
                     getpid(), static_cast<long long>(p->call_ns), p->call_interval,
                     p->displayed, *timing.CpuMs(), work_ms, gpu ? *gpu + p->copy_gpu_ms : NAN,
                     static_cast<unsigned long long>(id), p->generated, hitch, streaming, resize || p->resize,
                     static_cast<unsigned long long>(shaders), static_cast<unsigned long long>(graphics),
                     static_cast<unsigned long long>(compute));
        std::fflush(sink->file);
      }
      p->reported = true;
    }
  }
};

Token Begin() { return std::make_shared<State>(); }

void Command(const Token& frame, plume::RenderCommandList* list) {
  if (!frame || !list) return;
  auto* command = static_cast<plume::MetalCommandList*>(list)->mtl;
  if (!command) return;
  {
    std::lock_guard lock(frame->mutex);
    if (!frame->timing.AddCommand()) return;
  }
  command->addCompletedHandler([frame](MTL::CommandBuffer* done) {
    std::lock_guard lock(frame->mutex);
    frame->timing.CommandFinished(done->GPUStartTime(), done->GPUEndTime());
    frame->Flush();
  });
}

void Close(const Token& frame) {
  if (!frame) return;
  std::lock_guard lock(frame->mutex);
  frame->timing.CloseCommands();
  frame->Flush();
}

void FinishCpu(const Token& frame, uint64_t id, double frame_ms, double work_ms,
               bool hitch, bool streaming, bool resize, uint64_t shaders,
               uint64_t graphics, uint64_t compute) {
  if (!frame) return;
  std::lock_guard lock(frame->mutex);
  frame->id = id;
  frame->work_ms = work_ms;
  frame->hitch = hitch;
  frame->streaming = streaming;
  frame->resize = resize;
  frame->shaders = shaders;
  frame->graphics = graphics;
  frame->compute = compute;
  frame->timing.FinishCpu(frame_ms);
  frame->Flush();
}

PresentToken PreparePresent(const Token& frame, plume::RenderTexture* texture,
                            bool generated, double copy_gpu_ms, uint32_t width, uint32_t height) {
  if (!frame || !texture) return {};
  auto* drawable = static_cast<plume::MetalDrawable*>(texture)->mtl;
  if (!drawable) return {};
  auto present = std::make_shared<PresentState>();
  present->frame = frame;
  present->generated = generated;
  present->copy_gpu_ms = copy_gpu_ms;
  {
    std::lock_guard lock(frame->sink->mutex);
    present->call_ns = NowNs();
    if (frame->sink->previous_call)
      present->call_interval = double(present->call_ns - frame->sink->previous_call) / 1e6;
    frame->sink->previous_call = present->call_ns;
    present->resize = frame->sink->width && (width != frame->sink->width || height != frame->sink->height);
    frame->sink->width = width;
    frame->sink->height = height;
  }
  {
    std::lock_guard lock(frame->mutex);
    frame->presents.push_back(present);
  }
  drawable->addPresentedHandler([frame, present](MTL::Drawable* shown) {
    std::lock_guard lock(frame->mutex);
    present->displayed = shown->presentedTime();
    frame->Flush();
  });
  return present;
}

void CompletePresent(const PresentToken& present, bool accepted) {
  if (!present) return;
  if (auto frame = present->frame.lock()) {
    std::lock_guard lock(frame->mutex);
    present->accepted = accepted;
    present->resolved = true;
    frame->Flush();
  }
}

CopyToken TrackCopy(plume::RenderCommandList* list) {
  if (!list) return {};
  auto* command = static_cast<plume::MetalCommandList*>(list)->mtl;
  if (!command) return {};
  auto copy = std::make_shared<CopyState>();
  command->addCompletedHandler([copy](MTL::CommandBuffer* done) {
    const auto start = done->GPUStartTime(), end = done->GPUEndTime();
    if (start > 0 && end > start) copy->ms.store((end - start) * 1000.0, std::memory_order_release);
  });
  return copy;
}

double CopyMilliseconds(const CopyToken& copy) {
  return copy ? copy->ms.load(std::memory_order_acquire) : NAN;
}

}  // namespace mcla::gpu::metal_frame_log
