#include "metal_frame_log.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <format>
#include <mutex>
#include <vector>

#include <plume_metal.h>
#include <rex/logging/log_category.h>
#include <unistd.h>

#include "exit_fast.h"
#include "metal_frame_log_rules.h"
#include "metal_compile_counts.h"
#include "spdlog_console.h"

namespace mcla::gpu::metal_frame_log {
namespace {
int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Row {
  int64_t call_ns;
  double call_interval, displayed, cpu_frame, cpu_work, gpu;
  uint64_t id, shaders, graphics, compute;
  bool generated, resize;
};

struct Sink {
  std::mutex mutex;
  std::FILE* file = nullptr;
  int64_t previous_call = 0;
  uint32_t width = 0, height = 0;
  uint32_t rows = 0;
  DisplayOrder<Row> pending;
  DisplayCadence cadence;
  std::optional<Row> previous;
  std::optional<double> previous_gap;
  metal_compile_counts::FrameRecorder counts;

  Sink() {
    const auto path = LarecompLogFolder() / std::format("metal-presents-{}.csv", getpid());
    file = std::fopen(path.string().c_str(), "w");
    if (file) {
      std::fputs("ProcessID,SwapChainAddress,CPUStartQPC,FrameTime,PresentMode,DisplayedTime,PresentedTime,CPUFrameTime,CPUBusy,GPUTime,FrameId,Generated,Hitch,Resize,Shaders,GraphicsPipelines,ComputePipelines,DisplayInterval,OutOfOrder\n", file);
      REXLOG_INFO("[gpu] Metal frame log {}; CPUStartQPC is nanoseconds, PresentedTime is Metal seconds, DisplayedTime is milliseconds; GPUTime sums command-buffer durations; Hitch means DisplayInterval exceeds 50 ms", path.string());
    }
    else REXLOG_ERROR("[gpu] cannot open Metal frame log {}", path.string());
  }
  void Write(const Row& r, std::optional<double> gap, std::optional<double> duration) {
    if (file) {
      const auto display_duration = duration ? std::format("{:.6f}", *duration) : "NA";
      metal_compile_counts::Counts delta{};
      if (std::isfinite(r.cpu_frame)) {
        counts.Frame({r.shaders, r.graphics, r.compute}, [&](const auto& value) {
          delta = value;
          return true;
        });
      }
      std::fprintf(file, "%d,metal,%lld,%.6f,Metal,%s,%.9f,%.6f,%.6f,%.6f,%llu,%d,%d,%d,%llu,%llu,%llu,%.6f,%d\n",
          getpid(), static_cast<long long>(r.call_ns), r.call_interval, display_duration.c_str(), r.displayed,
          r.cpu_frame, r.cpu_work, r.gpu, static_cast<unsigned long long>(r.id), r.generated,
          DisplayHitch(gap), r.resize,
          static_cast<unsigned long long>(delta[0]), static_cast<unsigned long long>(delta[1]),
          static_cast<unsigned long long>(delta[2]), gap.value_or(NAN), !gap.has_value());
      if (++rows % 120 == 0) std::fflush(file);
    }
  }
  void Emit(Row r) {
    const auto gap = cadence.Observe(r.displayed);
    if (previous) Write(*previous, previous_gap, DisplayDuration(previous->displayed, r.displayed));
    previous = std::move(r);
    previous_gap = gap;
  }
  void Add(Row row) {
    pending.Push(row);
    // Callbacks are asynchronous. Keep a bounded window before ordering by the
    // time actually shown; an even later callback is marked out of order.
    if (pending.Ready()) Emit(pending.PopOldest());
  }
  void Finish() {
    pending.Drain([this](Row row) { Emit(std::move(row)); });
    if (previous) {
      Write(*previous, previous_gap, {});
      previous.reset();
      previous_gap.reset();
    }
    if (file) std::fflush(file);
  }
  ~Sink() {
    Finish();
    if (file) std::fclose(file);
  }
};

void FlushForExit();

struct FeedbackQueue {
  std::mutex mutex;
  std::deque<FeedbackSample> samples;
};
FeedbackQueue& FeedbackSamples() {
  static auto* queue = new FeedbackQueue;
  return *queue;
}

std::shared_ptr<Sink> GetSink() {
  static auto sink = std::make_shared<Sink>();
  static const bool registered = larecomp::exitfast::AddFlush("Metal frame log", &FlushForExit);
  if (!registered) REXLOG_ERROR("[gpu] cannot register Metal frame log exit flush");
  return sink;
}

void FlushForExit() {
  const auto sink = GetSink();
  std::lock_guard lock(sink->mutex);
  sink->Finish();
}
}  // namespace

struct CopyState {
  std::mutex mutex;
  std::shared_ptr<State> frame;
  bool done = false;
  double ms = NAN;
};

struct PresentState {
  std::weak_ptr<State> frame;
  int64_t call_ns = 0;
  double call_interval = 0;
  CopyToken copy;
  double displayed = 0;
  bool generated = false;
  bool accepted = false;
  bool resolved = false;
  bool reported = false;
  bool resize = false;
};

struct State {
  std::mutex mutex;
  Frame timing;
  std::shared_ptr<Sink> sink;
  FeedbackInfo feedback_info;
  bool feedback = false, feedback_set = false, feedback_sent = false;
  std::vector<std::shared_ptr<PresentState>> presents;
  uint64_t id = 0, shaders = 0, graphics = 0, compute = 0;
  double work_ms = 0;
  bool resize = false;

  // Called with mutex held. Callbacks can arrive in either order.
  void Flush() {
    if (!timing.Ready()) return;
    const auto gpu = timing.GpuMs();
    if (feedback && feedback_set && !feedback_sent) {
      auto& queue = FeedbackSamples();
      std::lock_guard queue_lock(queue.mutex);
      if (queue.samples.size() == 1024) queue.samples.pop_front();
      queue.samples.push_back({feedback_info, gpu.value_or(NAN)});
      feedback_sent = true;
    }
    if (!sink) return;
    for (const auto& p : presents) {
      if (p->reported || !p->resolved) continue;
      if (!p->accepted) { p->reported = true; continue; }
      if (!std::isfinite(p->displayed) || p->displayed <= 0) continue;
      double copy_ms = 0;
      if (p->copy) {
        std::lock_guard copy_lock(p->copy->mutex);
        if (!p->copy->done) continue;
        copy_ms = p->copy->ms;
      }
      std::lock_guard sink_lock(sink->mutex);
      sink->Add({p->call_ns, p->call_interval, p->displayed, *timing.CpuMs(), work_ms,
                 gpu ? *gpu + copy_ms : NAN, id, shaders, graphics, compute,
                 p->generated, resize || p->resize});
      p->reported = true;
    }
  }
};

Token Begin(bool csv, bool feedback) {
  auto frame = std::make_shared<State>();
  if (csv) frame->sink = GetSink();
  frame->feedback = feedback;
  return frame;
}

void SetFeedback(const Token& frame, const FeedbackInfo& info) {
  if (!frame || !frame->feedback) return;
  std::lock_guard lock(frame->mutex);
  frame->feedback_info = info;
  frame->feedback_set = true;
  frame->Flush();
}

std::vector<FeedbackSample> TakeFeedback() {
  auto& queue = FeedbackSamples();
  std::lock_guard lock(queue.mutex);
  std::vector<FeedbackSample> result(queue.samples.begin(), queue.samples.end());
  queue.samples.clear();
  return result;
}

void Command(const Token& frame, plume::RenderCommandList* list) {
  if (!frame || !list) return;
  auto* command = static_cast<plume::MetalCommandList*>(list)->mtl;
  if (!command) return;
  {
    std::lock_guard lock(frame->mutex);
    if (!frame->timing.AddCommand()) return;
  }
  command->addCompletedHandler(MTL::HandlerFunction{[frame](MTL::CommandBuffer* done) {
    std::lock_guard lock(frame->mutex);
    frame->timing.CommandFinished(done->GPUStartTime(), done->GPUEndTime());
    frame->Flush();
  }});
}

void Close(const Token& frame) {
  if (!frame) return;
  std::lock_guard lock(frame->mutex);
  frame->timing.CloseCommands();
  frame->Flush();
}

void FinishCpu(const Token& frame, uint64_t id, double frame_ms, double work_ms,
               bool resize, uint64_t shaders,
               uint64_t graphics, uint64_t compute) {
  if (!frame) return;
  std::lock_guard lock(frame->mutex);
  frame->id = id;
  frame->work_ms = work_ms;
  frame->resize = resize;
  frame->shaders = shaders;
  frame->graphics = graphics;
  frame->compute = compute;
  frame->timing.FinishCpu(frame_ms);
  frame->Flush();
}

PresentToken PreparePresent(const Token& frame, plume::RenderTexture* texture,
                            bool generated, const CopyToken& copy, uint32_t width, uint32_t height) {
  if (!frame || !frame->sink || !texture) return {};
  auto* drawable = static_cast<plume::MetalDrawable*>(texture)->mtl;
  if (!drawable) return {};
  auto present = std::make_shared<PresentState>();
  present->frame = frame;
  present->generated = generated;
  present->copy = copy;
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
    if (copy) {
      std::lock_guard copy_lock(copy->mutex);
      if (!copy->done) copy->frame = frame;
    }
  }
  drawable->addPresentedHandler(MTL::DrawablePresentedHandlerFunction{[frame, present](MTL::Drawable* shown) {
    std::lock_guard lock(frame->mutex);
    present->displayed = shown->presentedTime();
    frame->Flush();
  }});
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
  command->addCompletedHandler(MTL::HandlerFunction{[copy](MTL::CommandBuffer* done) {
    const auto start = done->GPUStartTime(), end = done->GPUEndTime();
    std::shared_ptr<State> frame;
    {
      std::lock_guard lock(copy->mutex);
      if (start > 0 && end > start) copy->ms = (end - start) * 1000.0;
      copy->done = true;
      frame = std::move(copy->frame);
    }
    if (frame) {
      std::lock_guard lock(frame->mutex);
      frame->Flush();
    }
  }});
  return copy;
}

}  // namespace mcla::gpu::metal_frame_log
