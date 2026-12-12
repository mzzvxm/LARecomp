#include "frame_generation_metal.h"

#include <condition_variable>
#include <mutex>
#include <thread>
#include <rex/logging/log_category.h>

#include "device.h"
#include "metal_external_lifetime.h"
#include "metal_external_work.h"

#import <MetalFX/MetalFX.h>

namespace mcla::gpu {
namespace {

struct Context {
  FgContextRequest request;
  __strong id<MTLFXFrameInterpolator> fx = nil;
  __strong id<MTLTexture> previous = nil;
  __strong id<MTLFence> history_fence = nil;
  bool history = false;
  uint64_t frame = 0;
};

class MetalFrameGeneration final : public FrameGenerationBackend {
 public:
  ~MetalFrameGeneration() override { Shutdown(); }
  void Probe(Device& device, FrameRing&) override { ProbeNative(device.device()); }
  void ProbeNative(plume::RenderDevice* device) {
    auto* metal = dynamic_cast<plume::MetalDevice*>(device);
    id<MTLDevice> native = metal ? (__bridge id<MTLDevice>)(void*)metal->mtl : nil;
    std::lock_guard lock(mu_);
    if (!native || ![MTLFXFrameInterpolatorDescriptor supportsDevice:native]) {
      status_.state=FgBackendState::kUnavailable;
      status_.reason="the Metal device does not support MetalFX frame interpolation";
      return;
    }
    device_=native; status_.state=FgBackendState::kAvailable; status_.provider="MetalFX";
    worker_=std::thread([this] { Work(); });
  }
  FgBackendStatus Status() const override { std::lock_guard lock(mu_); return status_; }
  void Request(const FgContextRequest& request) override {
    std::lock_guard lock(mu_);
    if (status_.failed || !worker_.joinable() || (wanted_ && requested_ == request) ||
        (ready_ && ready_->request == request)) return;
    requested_=request; wanted_=true; building_=false; ++generation_; cv_.notify_one();
  }
  bool Ready(const FgContextRequest& request) const override {
    std::lock_guard lock(mu_);
    return !status_.failed && ready_ && ready_->request == request;
  }
  uint64_t EstimateContextBytes(const FgContextRequest& request) const override {
    return uint64_t(request.generation_size[0]) * request.generation_size[1] * 8;
  }
  void Release() override {
    std::lock_guard lock(mu_); ++generation_; wanted_=false; building_=false; ready_.reset(); status_.context_bytes=0;
  }
  void ResetFailure() override {
    std::lock_guard lock(mu_);
    if (!creation_failed_) return;
    creation_failed_=false; status_.failed=false; status_.reason.clear();
    status_.state=FgBackendState::kAvailable;
  }
  void Fail(const std::string& reason) override {
    std::lock_guard lock(mu_);
    if (status_.failed) return;
    status_.failed=true; status_.reason=reason;
    REXLOG_ERROR("[gpu] MetalFX frame interpolation unavailable: {}", reason);
  }

  bool Generate(plume::RenderCommandList* list, const FgInputs& in) override {
    std::shared_ptr<Context> c;
    { std::lock_guard lock(mu_); if (!status_.failed) c=ready_; }
    auto* commands=dynamic_cast<plume::MetalCommandList*>(list);
    if (!c || !commands || !commands->mtl) { Fail("the Metal command list or context is missing"); return false; }
    for (int i=0;i<2;++i)
      if (in.render_size[i]!=c->request.render_size[i] || in.generation_size[i]!=c->request.generation_size[i]) return false;
    auto matches=[](const TemporalImage& image, uint32_t w, uint32_t h, plume::RenderFormat format) {
      return image.texture && image.width==w && image.height==h && image.format==format;
    };
    if (!matches(in.color,in.generation_size[0],in.generation_size[1],plume::RenderFormat::R16G16B16A16_FLOAT) ||
        !matches(in.output,in.generation_size[0],in.generation_size[1],plume::RenderFormat::R16G16B16A16_FLOAT) ||
        !matches(in.depth,in.render_size[0],in.render_size[1],plume::RenderFormat::R32_FLOAT) ||
        !matches(in.motion,in.render_size[0],in.render_size[1],plume::RenderFormat::R16G16_FLOAT)) {
      Fail("a frame texture has the wrong size or format"); return false;
    }
    auto native=[](const TemporalImage& image) -> id<MTLTexture> {
      return (__bridge id<MTLTexture>)(void*)plume::GetMetalTexture(image.texture);
    };
    id<MTLTexture> color=native(in.color), depth=native(in.depth), motion=native(in.motion), output=native(in.output);
    id<MTLFXFrameInterpolator> fx=c->fx;
    auto usable=[](id<MTLTexture> t, MTLTextureUsage u) { return t && (t.usage & u)==u; };
    if (!usable(color,fx.colorTextureUsage) || !usable(depth,fx.depthTextureUsage) ||
        !usable(motion,fx.motionTextureUsage) || !usable(output,fx.outputTextureUsage) || output.storageMode!=MTLStorageModePrivate) {
      Fail("a frame texture is missing or lacks the required Metal usage"); return false;
    }
    id<MTLFence> fence=[device_ newFence];
    if (!fence || !BeginMetalExternalWork(commands,(MTL::Fence*)(__bridge void*)fence)) {
      Fail("the Metal command handoff failed"); return false;
    }
    if (c->history) {
      commands->checkActiveBlitEncoder();
      commands->activeBlitEncoder->waitForFence((MTL::Fence*)(__bridge void*)c->history_fence);
      commands->endActiveBlitEncoder(); commands->activeType=plume::EncoderType::None;
    }
    fx.colorTexture=color; fx.prevColorTexture=c->history ? c->previous : color;
    fx.depthTexture=depth; fx.motionTexture=motion; fx.outputTexture=output; fx.fence=fence;
    // MetalFX accounts for the render-to-output ratio when it reads motion.
    fx.motionVectorScaleX=in.motion_scale[0]; fx.motionVectorScaleY=in.motion_scale[1];
    fx.jitterOffsetX=in.jitter[0]; fx.jitterOffsetY=in.jitter[1];
    fx.deltaTime=in.frame_time_ms/1000.0f; fx.nearPlane=in.camera_near; fx.farPlane=in.camera_far;
    fx.fieldOfView=in.camera_fov_y*(180.0f/3.14159265358979323846f);
    fx.aspectRatio=float(in.generation_size[0])/float(in.generation_size[1]); fx.depthReversed=YES;
    fx.shouldResetHistory=in.reset || !c->history || in.frame_id!=c->frame+1;
    id<MTLCommandBuffer> cb=(__bridge id<MTLCommandBuffer>)(void*)commands->mtl;
    KeepMetalResourcesUntilCompleted(cb,@[fx,fence,color,depth,motion,output,c->previous,c->history_fence]);
    [fx encodeToCommandBuffer:cb];
    EndMetalExternalWork(commands,(MTL::Fence*)(__bridge void*)fence);
    commands->checkActiveBlitEncoder();
    id<MTLBlitCommandEncoder> blit=(__bridge id<MTLBlitCommandEncoder>)(void*)commands->activeBlitEncoder;
    [blit copyFromTexture:color sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
              sourceSize:MTLSizeMake(in.generation_size[0],in.generation_size[1],1)
               toTexture:c->previous destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,0)];
    [blit updateFence:c->history_fence];
    commands->endActiveBlitEncoder(); commands->activeType=plume::EncoderType::None;
    constexpr uint64_t all=(uint64_t{1} << plume::MetalBarrierStage::COUNT)-1;
    commands->setBarrier(uint64_t{1} << plume::MetalBarrierStage::COPY,all);
    c->history=true; c->frame=in.frame_id;
    return true;
  }
  void Shutdown() override {
    { std::lock_guard lock(mu_); stop_=true; cv_.notify_all(); }
    if (worker_.joinable()) worker_.join();
    std::lock_guard lock(mu_); ready_.reset(); device_=nil;
  }

 private:
  void Work() {
    for (;;) {
      FgContextRequest request; uint64_t generation;
      {
        std::unique_lock lock(mu_);
        cv_.wait(lock,[this] { return stop_ || (wanted_ && !building_); });
        if (stop_) return;
        building_=true; request=requested_; generation=generation_;
      }
      @autoreleasepool {
        auto c=std::make_shared<Context>(); c->request=request;
        if (request.render_size[0] && request.render_size[1] && request.generation_size[0] && request.generation_size[1]) {
          MTLFXFrameInterpolatorDescriptor* d=[MTLFXFrameInterpolatorDescriptor new];
          d.inputWidth=request.render_size[0]; d.inputHeight=request.render_size[1];
          d.outputWidth=request.generation_size[0]; d.outputHeight=request.generation_size[1];
          d.colorTextureFormat=d.outputTextureFormat=MTLPixelFormatRGBA16Float;
          d.depthTextureFormat=MTLPixelFormatR32Float; d.motionTextureFormat=MTLPixelFormatRG16Float;
          c->fx=[d newFrameInterpolatorWithDevice:device_];
          MTLTextureDescriptor* t=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                width:request.generation_size[0] height:request.generation_size[1] mipmapped:NO];
          t.storageMode=MTLStorageModePrivate; t.usage=c->fx.colorTextureUsage;
          c->previous=[device_ newTextureWithDescriptor:t]; c->history_fence=[device_ newFence];
        }
        std::lock_guard lock(mu_);
        if (generation!=generation_ || !wanted_) continue;
        building_=false; wanted_=false;
        if (c->fx && c->previous && c->history_fence) {
          status_.context_bytes=c->previous.allocatedSize; ready_=std::move(c);
          status_.state=FgBackendState::kAvailable; status_.reason.clear();
        }
        else { status_.state=FgBackendState::kUnavailable; status_.failed=true; creation_failed_=true;
          status_.reason="MetalFX could not create the interpolator or its history";
          REXLOG_WARN("[gpu] {}",status_.reason); }
      }
    }
  }
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::thread worker_;
  __strong id<MTLDevice> device_=nil;
  std::shared_ptr<Context> ready_;
  FgContextRequest requested_;
  FgBackendStatus status_;
  uint64_t generation_=0;
  bool wanted_=false, building_=false, stop_=false, creation_failed_=false;
};
}  // namespace

std::unique_ptr<FrameGenerationBackend> MakeMetalFrameGeneration() { return std::make_unique<MetalFrameGeneration>(); }
std::unique_ptr<FrameGenerationBackend> MakeMetalFrameGenerationForTest(plume::RenderDevice* device) {
  auto backend=std::make_unique<MetalFrameGeneration>(); backend->ProbeNative(device); return backend;
}
}  // namespace mcla::gpu
