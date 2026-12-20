#include "temporal_metal.h"

#include <condition_variable>
#include <mutex>
#include <thread>
#include <rex/logging/log_category.h>

#include "device.h"
#include "metal_external_lifetime.h"
#include "metal_external_work.h"
#include "metal_reactive_mask.h"
#include "metal_temporal_plan.h"

#import <MetalFX/MetalFX.h>

namespace mcla::gpu {
namespace {

struct Context {
  BackendRequest request;
  __strong id<MTLFXTemporalScaler> scaler = nil;
  bool dispatched = false;
};

class MetalBackend final : public TemporalBackend {
 public:
  explicit MetalBackend(std::function<void(uint32_t, uint32_t)> scaler_failure = {}, bool refuse_scaler = false)
      : scaler_failure_(std::move(scaler_failure)), refuse_scaler_(refuse_scaler) {}
  ~MetalBackend() override { Shutdown(); }
  const char* Name() const override { return "MetalFX"; }

  void Probe(Device& device, FrameRing&) override { ProbeNative(device.device()); }
  void ProbeNative(plume::RenderDevice* device) {
    auto* metal = dynamic_cast<plume::MetalDevice*>(device);
    id<MTLDevice> native = metal ? (__bridge id<MTLDevice>)(void*)metal->mtl : nil;
    const bool supported = native && [MTLFXTemporalScalerDescriptor supportsDevice:native];
    const float minimum = supported ? [MTLFXTemporalScalerDescriptor supportedInputContentMinScaleForDevice:native] : 0;
    const float maximum = supported ? [MTLFXTemporalScalerDescriptor supportedInputContentMaxScaleForDevice:native] : 0;
    if (const char* reason = MetalFxProbeRefusal(native != nil, supported, minimum, maximum)) {
      SetUnavailable(reason, true); return;
    }
    NSError* error = nil;
    id<MTLComputePipelineState> maskPipeline = MakeMetalReactiveMaskPipeline(native, &error);
    if (!maskPipeline) {
      SetUnavailable(error ? error.localizedDescription.UTF8String : "the reactive mask pipeline could not be made", true);
      return;
    }
    const auto modes = MetalFxModeMask(minimum, maximum);
    std::lock_guard lock(mu_);
    if (worker_.joinable()) return;
    device_ = native; mask_pipeline_ = maskPipeline;
    status_.state = BackendState::kAvailable;
    status_.provider = "MetalFX";
    status_.metalfx_modes = modes;
    status_.metalfx_min_scale = minimum;
    status_.metalfx_max_scale = maximum;
    REXLOG_INFO("[gpu] MetalFX supports input scale ratios {} to {}; available mode mask {}", minimum, maximum, modes);
    worker_ = std::thread([this] { Work(); });
  }
  BackendStatus Status() const override { std::lock_guard lock(mu_); return status_; }
  void Request(const BackendRequest& request) override { Set(0, request); }
  void Prepare(const BackendRequest& request) override {
    if (!Ready(request)) Set(1, request);
  }
  bool Ready(const BackendRequest& request) const override { return Has(0, request); }
  bool PreparedReady(const BackendRequest& request) const override { return Has(0, request) || Has(1, request); }
  bool Commit(const BackendRequest& request) override {
    return CommitWithTargets(request, [] { return true; });
  }
  bool CommitWithTargets(const BackendRequest& request, const std::function<bool()>& targets) override {
    std::lock_guard lock(mu_);
    if (status_.failed) return false;
    const bool current = slots_[0].ready && slots_[0].ready->request == request;
    if (!current && (!slots_[1].ready || !(slots_[1].ready->request == request))) return false;
    if (!targets()) return false;
    if (current) return true;
    ++slots_[0].generation;
    slots_[0].wanted = false;
    slots_[0].ready = std::move(slots_[1].ready);
    ++slots_[1].generation;
    slots_[1].wanted = false;
    return true;
  }
  void CancelPrepared() override { Clear(1); }
  void Release() override { Clear(0); Clear(1); }
  void Fail(const std::string& reason) override {
    SetUnavailable(reason, false);
  }

  bool Upscale(plume::RenderCommandList* list, const TemporalInputs& inputs) override {
    std::shared_ptr<Context> context;
    { std::lock_guard lock(mu_); if (!status_.failed) context = slots_[0].ready; }
    auto* commands = dynamic_cast<plume::MetalCommandList*>(list);
    if (!context || !commands || !commands->mtl) return false;
    const auto& request = context->request;
    for (int axis = 0; axis < 2; ++axis) {
      if (inputs.render_size[axis] != request.render_size[axis] ||
          inputs.output_size[axis] != request.output_size[axis]) {
        const std::string reason = "MetalFX skipped a frame: input " + std::to_string(inputs.render_size[0]) + "x" +
            std::to_string(inputs.render_size[1]) + " to " + std::to_string(inputs.output_size[0]) + "x" +
            std::to_string(inputs.output_size[1]) + " does not match the scaler " +
            std::to_string(request.render_size[0]) + "x" + std::to_string(request.render_size[1]) + " to " +
            std::to_string(request.output_size[0]) + "x" + std::to_string(request.output_size[1]);
        std::lock_guard lock(mu_);
        if (reason != last_size_mismatch_) REXLOG_WARN("[gpu] {}", reason);
        last_size_mismatch_ = reason;
        return false;
      }
    }
    { std::lock_guard lock(mu_); last_size_mismatch_.clear(); }
    auto texture = [](const TemporalImage& image) -> id<MTLTexture> {
      return (__bridge id<MTLTexture>)(void*)plume::GetMetalTexture(image.texture);
    };
    id<MTLTexture> color=texture(inputs.color), depth=texture(inputs.depth);
    id<MTLTexture> motion=texture(inputs.motion), output=texture(inputs.output);
    id<MTLTexture> reactive=texture(inputs.mask), transparency=texture(inputs.transparency);
    if ((inputs.mask.texture && !reactive) || (inputs.transparency.texture && !transparency)) {
      Fail("a reactive or transparency mask has no Metal texture"); return false;
    }
    id<MTLFXTemporalScaler> scaler=context->scaler;
    id<MTLFence> fence=[device_ newFence];
    auto check = [this](const char* name, id<MTLTexture> image, MTLTextureUsage required) {
      if (!image) { Fail(std::string(name) + " texture is missing"); return false; }
      if ((image.usage & required) != required) {
        Fail(std::string(name) + " texture usage is " + std::to_string(image.usage) +
             "; MetalFX requires " + std::to_string(required));
        return false;
      }
      return true;
    };
    if (!check("color", color, scaler.colorTextureUsage) ||
        !check("depth", depth, scaler.depthTextureUsage) ||
        !check("motion", motion, scaler.motionTextureUsage) ||
        !check("output", output, scaler.outputTextureUsage)) return false;
    auto validMask = [&](id<MTLTexture> mask) {
      return !mask || (mask.width == request.render_size[0] && mask.height == request.render_size[1] &&
                       mask.pixelFormat == MTLPixelFormatR8Unorm && (mask.usage & MTLTextureUsageShaderRead));
    };
    if (!validMask(reactive) || !validMask(transparency)) {
      Fail("a reactive or transparency mask has the wrong size, format or usage"); return false;
    }
    if (!fence) { Fail("the Metal fence could not be created"); return false; }
    auto* nativeFence = (MTL::Fence*)(__bridge void*)fence;
    if (!BeginMetalExternalWork(commands, nativeFence)) { Fail("MetalFX command handoff failed"); return false; }
    id<MTLCommandBuffer> cb=(__bridge id<MTLCommandBuffer>)(void*)commands->mtl;
    id<MTLTexture> mask=EncodeMetalReactiveMask(device_, cb, fence, mask_pipeline_, reactive, transparency);
    if ((reactive || transparency) && !mask) { Fail("the MetalFX reactive masks could not be combined"); return false; }
    scaler.colorTexture=color; scaler.depthTexture=depth; scaler.motionTexture=motion; scaler.outputTexture=output;
    scaler.reactiveMaskTexture=mask;
    scaler.fence=fence; scaler.depthReversed=YES;
    const auto frame=MetalTemporalFrameFor(inputs, context->dispatched);
    scaler.motionVectorScaleX=frame.motion_x; scaler.motionVectorScaleY=frame.motion_y;
    scaler.jitterOffsetX=frame.jitter_x; scaler.jitterOffsetY=frame.jitter_y; scaler.reset=frame.reset;
    // MetalCommandList::begin uses commandBufferWithUnretainedReferences, so keep the scaler and its resources alive until completion.
    NSMutableArray* resources=[NSMutableArray arrayWithArray:@[scaler, fence, color, depth, motion, output, mask_pipeline_]];
    if (reactive) [resources addObject:reactive];
    if (transparency) [resources addObject:transparency];
    if (mask) [resources addObject:mask];
    KeepMetalResourcesUntilCompleted(cb, resources);
    [scaler encodeToCommandBuffer:cb];
    context->dispatched = true;
    EndMetalExternalWork(commands, nativeFence);
    return true;
  }

  void Shutdown() override {
    { std::lock_guard lock(mu_); stop_ = true; cv_.notify_all(); }
    if (worker_.joinable()) worker_.join();
    std::lock_guard lock(mu_);
    for (auto& slot : slots_) { ++slot.generation; slot.wanted = false; slot.ready.reset(); }
    device_ = nil; mask_pipeline_ = nil;
  }

 private:
  void SetUnavailable(const std::string& reason, bool probe) {
    std::lock_guard lock(mu_);
    if (status_.failed) return;
    status_.state = BackendState::kUnavailable;
    status_.failed = true;
    status_.reason = reason;
    if (probe) REXLOG_WARN("[gpu] MetalFX unavailable: {}", reason);
    else REXLOG_ERROR("[gpu] MetalFX unavailable: {}", reason);
  }
  struct Slot { BackendRequest request; uint64_t generation = 0; bool wanted = false; bool building = false; bool refused = false; std::shared_ptr<Context> ready; };
  void Set(int index, const BackendRequest& request) {
    std::lock_guard lock(mu_);
    auto& slot=slots_[index];
    if (slot.ready && slot.ready->request == request) {
      if (!(slot.request == request)) { ++slot.generation; slot.wanted=false; slot.building=false; slot.refused=false; }
      return;
    }
    if (status_.failed || !worker_.joinable() || (slot.wanted && slot.request == request) ||
        (slot.refused && slot.request == request)) return;
    slot.request=request; slot.wanted=true; slot.building=false; slot.refused=false; status_.reason.clear(); ++slot.generation; cv_.notify_one();
  }
  void Clear(int index) {
    std::lock_guard lock(mu_);
    auto& slot=slots_[index]; ++slot.generation; slot.wanted=false; slot.building=false; slot.refused=false; slot.ready.reset();
  }
  bool Has(int index, const BackendRequest& request) const {
    std::lock_guard lock(mu_);
    return !status_.failed && slots_[index].ready && slots_[index].ready->request == request;
  }
  void Work() {
    for (;;) {
      int index; uint64_t generation; BackendRequest request;
      {
        std::unique_lock lock(mu_);
        auto pending = [](const Slot& slot) { return slot.wanted && !slot.building &&
            (!slot.ready || !(slot.ready->request == slot.request)); };
        cv_.wait(lock, [this, &pending] { return stop_ || pending(slots_[0]) || pending(slots_[1]); });
        if (stop_) return;
        index = pending(slots_[0]) ? 0 : 1;
        auto& slot=slots_[index]; slot.building=true; generation=slot.generation; request=slot.request;
      }
      @autoreleasepool {
        MTLFXTemporalScalerDescriptor* desc=[MTLFXTemporalScalerDescriptor new];
        desc.inputWidth=request.render_size[0]; desc.inputHeight=request.render_size[1];
        desc.outputWidth=request.output_size[0]; desc.outputHeight=request.output_size[1];
        desc.colorTextureFormat=MTLPixelFormatRGBA16Float; desc.depthTextureFormat=MTLPixelFormatR32Float;
        desc.motionTextureFormat=MTLPixelFormatRG16Float; desc.outputTextureFormat=MTLPixelFormatRGBA16Float;
        desc.reactiveMaskTextureEnabled=YES; desc.reactiveMaskTextureFormat=MTLPixelFormatR8Unorm;
        desc.autoExposureEnabled=YES;
        auto context=std::make_shared<Context>(); context->request=request;
        const bool valid_size = request.render_size[0] && request.render_size[1] && request.output_size[0] && request.output_size[1];
        if (valid_size && !refuse_scaler_)
          context->scaler=[desc newTemporalScalerWithDevice:device_];
        std::lock_guard lock(mu_);
        auto& slot=slots_[index];
        if (slot.generation != generation || !slot.wanted) continue;
        slot.building=false;
        if (context->scaler) { slot.ready=std::move(context); status_.reason.clear(); last_creation_refusal_.clear(); }
        else { slot.wanted=false; slot.refused=true;
               if (valid_size && scaler_failure_) scaler_failure_(request.output_size[0], request.output_size[1]);
               status_.reason=(valid_size ? "MetalFX refused the " : "MetalFX scaler request has an empty size: ") + std::to_string(request.render_size[0]) + "x" +
                   std::to_string(request.render_size[1]) + " to " + std::to_string(request.output_size[0]) +
                   "x" + std::to_string(request.output_size[1]) + " scaler";
               if (status_.reason != last_creation_refusal_) REXLOG_WARN("[gpu] {}", status_.reason);
               last_creation_refusal_ = status_.reason;
               if (uint32_t(request.mode) < kFsrModeCount) status_.metalfx_modes &= ~(1u << uint32_t(request.mode)); }
      }
    }
  }

  mutable std::mutex mu_;
  std::function<void(uint32_t, uint32_t)> scaler_failure_;
  const bool refuse_scaler_ = false;
  std::condition_variable cv_;
  std::thread worker_;
  __strong id<MTLDevice> device_ = nil;
  __strong id<MTLComputePipelineState> mask_pipeline_ = nil;
  Slot slots_[2];
  BackendStatus status_;
  std::string last_creation_refusal_;
  std::string last_size_mismatch_;
  bool stop_ = false;
};
std::unique_ptr<MetalBackend> MakeRecordedMetalBackend(Device& device, bool refuse_scaler) {
  return std::make_unique<MetalBackend>(device.MetalScalerFailureRecorder(), refuse_scaler);
}
}  // namespace

std::unique_ptr<TemporalBackend> MakeMetalBackend(Device& device) {
  return MakeRecordedMetalBackend(device, false);
}
std::unique_ptr<TemporalBackend> MakeMetalBackendForTest(
    plume::RenderDevice* device, std::function<void(uint32_t, uint32_t)> scaler_failure, bool refuse_scaler) {
  auto backend=std::make_unique<MetalBackend>(std::move(scaler_failure), refuse_scaler);
  backend->ProbeNative(device); return backend;
}
std::unique_ptr<TemporalBackend> MakeRecordedMetalBackendForTest(
    plume::RenderDevice* native_device, Device& device, bool refuse_scaler) {
  auto backend = MakeRecordedMetalBackend(device, refuse_scaler);
  backend->ProbeNative(native_device);
  return backend;
}

}  // namespace mcla::gpu
