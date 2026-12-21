#include <plume_metal.h>
#include "temporal_metal.h"
#include "metal_temporal_plan.h"
#include "metal_reactive_mask.h"
#include "output_fallback.h"
#include "output_guard.h"
#include "device.h"
#include "vulkan_pipeline_cache.h"
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include <rex/logging/logger.h>
#include <chrono>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <dlfcn.h>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }
namespace mcla::gpu {
Device::Device() = default;
Device::~Device() = default;
struct MetalScalerFailureTest {
  static void Configure(Device& device, const std::filesystem::path& path) {
    device.output_state_ = std::make_unique<output_fallback::Session>(path, "test GPU", "test build");
  }
};
}
using namespace mcla::gpu;

static bool Wait(TemporalBackend& backend, const BackendRequest& request, bool prepared) {
  for (int i=0; i<1000; ++i) {
    if (prepared ? backend.PreparedReady(request) : backend.Ready(request)) return true;
    if (backend.Status().failed) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

static void Anchor() {}

// The SDK's libraries allocate every operator new block with a header, so an executable that starts a thread must carry the
// SDK's operator new and delete (rexglue_link_host_allocator). Without them the system's libc++ frees the thread's own
// bookkeeping with plain free() when the thread ends, and the process traps after the test has already run.
static bool OwnsAllocationFunctions() {
  Dl_info self{}, allocate{}, release{};
  auto* newFunction = static_cast<void* (*)(std::size_t)>(&::operator new);
  auto* deleteFunction = static_cast<void (*)(void*) noexcept>(&::operator delete);
  return dladdr(reinterpret_cast<void*>(&Anchor), &self) &&
         dladdr(reinterpret_cast<void*>(newFunction), &allocate) && allocate.dli_fbase == self.dli_fbase &&
         dladdr(reinterpret_cast<void*>(deleteFunction), &release) && release.dli_fbase == self.dli_fbase;
}

// Feed the same history and current frame to separate scaler contexts. A full
// reactive mask should preserve more of the changed current frame than zero.
static std::vector<float> ReactiveResult(plume::RenderDevice* device, id<MTLDevice> native, uint8_t maskValue,
                                         bool combined, bool resetLast=false,
                                         bool transparencyOnly=false, bool omitMask=false) {
  constexpr unsigned in=64, out=128;
  auto backend=MakeMetalBackendForTest(device);
  BackendRequest request;
  request.render_size[0]=request.render_size[1]=in;
  request.output_size[0]=request.output_size[1]=out;
  backend->Request(request);
  if (!Wait(*backend, request, false)) return {};
  auto make=[&](plume::RenderFormat format) {
    return device->createTexture(plume::RenderTextureDesc::Texture2D(in,in,1,format));
  };
  auto color=make(plume::RenderFormat::R16G16B16A16_FLOAT), depth=make(plume::RenderFormat::R32_FLOAT);
  auto motion=make(plume::RenderFormat::R16G16_FLOAT), reactive=make(plume::RenderFormat::R8_UNORM);
  auto transparency=make(plume::RenderFormat::R8_UNORM);
  auto output=device->createTexture(plume::RenderTextureDesc::Texture2D(out,out,1,
      plume::RenderFormat::R16G16B16A16_FLOAT, OutputFlagsFor(Upscaler::kMetalFx)));
  auto nativeTexture=[](const auto& value) -> id<MTLTexture> {
    return (__bridge id<MTLTexture>)(void*)plume::GetMetalTexture(value.get());
  };
  if (!color || !depth || !motion || !reactive || !transparency || !output) return {};
  auto queue=device->createCommandQueue(plume::RenderCommandListType::DIRECT);
  auto list=queue ? queue->createCommandList() : nullptr;
  auto* metalList=dynamic_cast<plume::MetalCommandList*>(list.get());
  id<MTLBuffer> colors=[native newBufferWithLength:in*in*8 options:MTLResourceStorageModeShared];
  id<MTLBuffer> depths=[native newBufferWithLength:in*in*4 options:MTLResourceStorageModeShared];
  id<MTLBuffer> motions=[native newBufferWithLength:in*in*4 options:MTLResourceStorageModeShared];
  id<MTLBuffer> masks=[native newBufferWithLength:in*in options:MTLResourceStorageModeShared];
  id<MTLBuffer> zeros=[native newBufferWithLength:in*in options:MTLResourceStorageModeShared];
  id<MTLBuffer> result=[native newBufferWithLength:out*out*8 options:MTLResourceStorageModeShared];
  if (!metalList || !colors || !depths || !motions || !masks || !zeros || !result) return {};
  std::memset(masks.contents,maskValue,in*in); std::memset(zeros.contents,0,in*in);
  std::memset(motions.contents,0,in*in*4);
  for (unsigned i=0; i<in*in; ++i) static_cast<float*>(depths.contents)[i]=0.5f;
  for (unsigned frame=0; frame<9; ++frame) {
    auto* pixels=static_cast<_Float16*>(colors.contents);
    for (unsigned i=0; i<in*in; ++i) {
      const bool bright=((i/in+i%in) & 1) != 0;
      const float red=bright ? (frame==8 ? 0.78f : 0.8f) : (frame==8 ? 0.22f : 0.2f);
      pixels[i*4]=red; pixels[i*4+1]=0.25f; pixels[i*4+2]=0.25f; pixels[i*4+3]=1;
    }
    list->begin();
    id<MTLCommandBuffer> cb=(__bridge id<MTLCommandBuffer>)(void*)metalList->mtl;
    metalList->checkActiveBlitEncoder();
    id<MTLBlitCommandEncoder> blit=(__bridge id<MTLBlitCommandEncoder>)(void*)metalList->activeBlitEncoder;
    auto upload=[&](id<MTLBuffer> src,id<MTLTexture> dst,unsigned pitch) {
      [blit copyFromBuffer:src sourceOffset:0 sourceBytesPerRow:pitch sourceBytesPerImage:pitch*in
                sourceSize:MTLSizeMake(in,in,1) toTexture:dst destinationSlice:0 destinationLevel:0
         destinationOrigin:MTLOriginMake(0,0,0)];
    };
    upload(colors,nativeTexture(color),in*8); upload(depths,nativeTexture(depth),in*4);
    upload(motions,nativeTexture(motion),in*4); upload(masks,nativeTexture(reactive),in);
    if (combined || transparencyOnly) upload(transparencyOnly ? masks : zeros,nativeTexture(transparency),in);
    TemporalInputs inputs;
    inputs.render_size[0]=inputs.render_size[1]=in; inputs.output_size[0]=inputs.output_size[1]=out;
    inputs.color.texture=color.get(); inputs.depth.texture=depth.get(); inputs.motion.texture=motion.get();
    inputs.output.texture=output.get();
    if (!transparencyOnly && !omitMask) inputs.mask.texture=reactive.get();
    if (combined || transparencyOnly) inputs.transparency.texture=transparency.get();
    inputs.reset=frame == 0 || (resetLast && frame == 8);
    inputs.jitter[0]=(frame % 2 ? 0.25f : -0.25f);
    if (!backend->Upscale(list.get(),inputs)) return {};
    metalList->checkActiveBlitEncoder();
    blit=(__bridge id<MTLBlitCommandEncoder>)(void*)metalList->activeBlitEncoder;
    [blit copyFromTexture:nativeTexture(output) sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
               sourceSize:MTLSizeMake(out,out,1) toBuffer:result destinationOffset:0
       destinationBytesPerRow:out*8 destinationBytesPerImage:out*out*8];
    list->end(); queue->executeCommandLists(list.get()); [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted) return {};
  }
  const auto* pixels=static_cast<const _Float16*>(result.contents);
  std::vector<float> red;
  for (unsigned y=32; y<96; ++y) for (unsigned x=32; x<96; ++x) red.push_back(pixels[(y*out+x)*4]);
  backend->Shutdown();
  return red;
}

// The producer uses an untracked texture, as Plume does. The long blit before
// the write makes an omitted producer-to-combine fence visible in the output.
static bool ReactiveProducerWait(id<MTLDevice> native) {
  constexpr unsigned size=64, bytes=size*size;
  MTLTextureDescriptor* desc=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
      width:size height:size mipmapped:NO];
  desc.storageMode=MTLStorageModePrivate; desc.hazardTrackingMode=MTLHazardTrackingModeUntracked;
  desc.usage=MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
  id<MTLTexture> a=[native newTextureWithDescriptor:desc], b=[native newTextureWithDescriptor:desc];
  id<MTLBuffer> zero=[native newBufferWithLength:bytes options:MTLResourceStorageModeShared];
  id<MTLBuffer> full=[native newBufferWithLength:bytes options:MTLResourceStorageModeShared];
  id<MTLBuffer> result=[native newBufferWithLength:bytes options:MTLResourceStorageModeShared];
  id<MTLBuffer> work=[native newBufferWithLength:32*1024*1024 options:MTLResourceStorageModePrivate];
  id<MTLCommandQueue> queue=[native newCommandQueue]; id<MTLFence> fence=[native newFence];
  NSError* error=nil; id<MTLComputePipelineState> pipeline=MakeMetalReactiveMaskPipeline(native,&error);
  if (!a || !b || !zero || !full || !result || !work || !queue || !fence || !pipeline) return false;
  std::memset(zero.contents,0,bytes); std::memset(full.contents,255,bytes);
  auto upload=[&](id<MTLBlitCommandEncoder> encoder,id<MTLBuffer> src,id<MTLTexture> dst) {
    [encoder copyFromBuffer:src sourceOffset:0 sourceBytesPerRow:size sourceBytesPerImage:bytes
                 sourceSize:MTLSizeMake(size,size,1) toTexture:dst destinationSlice:0 destinationLevel:0
          destinationOrigin:MTLOriginMake(0,0,0)];
  };
  id<MTLCommandBuffer> init=[queue commandBuffer]; id<MTLBlitCommandEncoder> blit=[init blitCommandEncoder];
  upload(blit,zero,a); upload(blit,zero,b); [blit endEncoding]; [init commit]; [init waitUntilCompleted];
  if (init.status != MTLCommandBufferStatusCompleted) return false;
  id<MTLCommandBuffer> cb=[queue commandBuffer]; blit=[cb blitCommandEncoder];
  for (unsigned i=0; i<32; ++i) [blit fillBuffer:work range:NSMakeRange(0,work.length) value:uint8_t(i)];
  upload(blit,full,a); [blit updateFence:fence]; [blit endEncoding];
  id<MTLTexture> combined=EncodeMetalReactiveMask(native,cb,fence,pipeline,a,b);
  if (!combined) return false;
  blit=[cb blitCommandEncoder]; [blit waitForFence:fence];
  [blit copyFromTexture:combined sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
             sourceSize:MTLSizeMake(size,size,1) toBuffer:result destinationOffset:0
      destinationBytesPerRow:size destinationBytesPerImage:bytes];
  [blit endEncoding]; [cb commit]; [cb waitUntilCompleted];
  if (cb.status != MTLCommandBufferStatusCompleted) return false;
  const auto* values=static_cast<const uint8_t*>(result.contents);
  unsigned wrong=0; for (unsigned i=0; i<bytes; ++i) wrong += values[i] != 255;
  std::printf("reactive producer wait: %u wrong pixels\n",wrong);
  return wrong == 0;
}

int main(int argc, char** argv) {
  if (!OwnsAllocationFunctions()) {
    std::puts("operator new and delete are not this executable's own: link the SDK's host allocator");
    return 2;
  }
  @autoreleasepool {
    const bool badWait=argc == 2 && std::string(argv[1]) == "--bad-wait";
    const bool expectRetained=argc == 2 && std::string(argv[1]) == "--expect-retained";
    const bool dropTransparency=argc == 2 && std::string(argv[1]) == "--drop-transparency";
    const bool maskResponse=argc == 2 && std::string(argv[1]) == "--mask-response";
    if (argc > 2 || (argc == 2 && !badWait && !expectRetained && !dropTransparency && !maskResponse)) return 2;
    {
      rex::log::LogCaptureSink probeLog;
      auto guard = rex::GetLogger().AddSink(probeLog);
      auto unavailable = MakeMetalBackendForTest(nullptr);
      std::vector<rex::log::CapturedMessage> messages;
      probeLog.CopySince(0, messages);
      bool warning = false;
      for (const auto& message : messages)
        if (message.text.find("MetalFX unavailable:") != std::string::npos &&
            message.level == rex::log::Level::kWarn) warning = true;
      const auto status = unavailable->Status();
      if (!warning || !status.failed || status.reason.empty() || MetalFxUnavailableReason(status) != status.reason ||
          MetalFxUnavailableReason(BackendStatus{}) != "reason unavailable") return 1;
    }
    if (MetalFxModeMask(1.0f, 2.0f) != 15 || MetalFxModeMask(1.0f, 1.4f) != 1 ||
        MetalFxModeMask(1.00001f, 1.49999f) != 0 ||
        MetalFxModeMask(2.5f, 3.0f) != 16) return 1;
    if (!MetalFxProbeRefusal(false, false, 0, 0) || !MetalFxProbeRefusal(true, false, 1.0f, 3.0f) ||
        !MetalFxProbeRefusal(true, true, 1.00001f, 1.49999f) ||
        MetalFxProbeRefusal(true, true, 1.0f, 3.0f)) return 1;
    const auto plainFlags = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;
    const auto metalFlags = OutputFlagsFor(Upscaler::kMetalFx);
    if (OutputFlagsFor(Upscaler::kOff) != plainFlags || OutputFlagsFor(Upscaler::kFsr31) != plainFlags ||
        !MetalFxOutputChanges(64, 64, plainFlags, 64, 64, metalFlags) ||
        !MetalFxOutputChanges(64, 64, metalFlags, 128, 64, metalFlags) ||
        MetalFxOutputChanges(64, 64, metalFlags, 64, 64, metalFlags)) return 1;
    std::puts("PASS: MetalFX mode mask, probe refusal and output flags");
    auto api=plume::CreateMetalInterface();
    auto device=api ? api->createDevice("") : nullptr;
    auto* nativeDevice=dynamic_cast<plume::MetalDevice*>(device.get());
    if (!nativeDevice || !nativeDevice->mtl) return 2;
    id<MTLDevice> native=(__bridge id<MTLDevice>)(void*)nativeDevice->mtl;
    if (![MTLFXTemporalScalerDescriptor supportsDevice:native]) {
      std::puts("SKIPPED: the device does not support MetalFX temporal scaling");
      return 0;
    }
    {
      const auto path = std::filesystem::temp_directory_path() /
          ("larecomp-scaler-failure-" + std::to_string(getpid()));
      if (std::filesystem::exists(path)) return 1;
      Device gameDevice;
      MetalScalerFailureTest::Configure(gameDevice, path);
      rex::log::LogCaptureSink failureLog;
      auto failureGuard = rex::GetLogger().AddSink(failureLog);
      const auto before = failureLog.GetLatestSequence();
      auto failScaler=MakeRecordedMetalBackendForTest(device.get(), gameDevice, true);
      BackendRequest request;
      request.render_size[0]=2560; request.render_size[1]=1440;
      failScaler->Request(request);
      for (int i=0; i<500 && failScaler->Status().reason.empty(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      if (failScaler->Status().reason.empty() || std::filesystem::exists(path)) {
        std::puts("FAIL: an empty scaler request was recorded as an allocation failure");
        return 1;
      }
      request.output_size[0]=5120; request.output_size[1]=2880;
      failScaler->Request(request);
      for (int i=0; i<500 && !std::filesystem::exists(path); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      failScaler->Shutdown();
      if (!std::filesystem::exists(path)) {
        std::puts("FAIL: refused MetalFX scaler did not report the requested output");
        return 1;
      }
      std::error_code error;
      output_fallback::Session next(path, "test GPU", "test build");
      const bool saved = next.Previous(5120, 2880, error) == output_fallback::Match::kYes && !error;
      const auto decision = output_guard::Choose(
          output_guard::RequestFor(5120, 2880, 1, true, false, false), 0, 20ull << 30, next);
      const bool capped = decision.reason == output_guard::Reason::kPreviousFailure &&
                          decision.width == 3840 && decision.height == 2160;
      std::vector<rex::log::CapturedMessage> messages;
      failureLog.CopySince(before, messages);
      bool logged = false;
      for (const auto& message : messages)
        if (message.text.find("upscaler allocation for 5120x2880 output failed; recorded for a 3840x2160 next-start fallback") != std::string::npos) logged = true;
      std::filesystem::remove(path, error);
      auto lock = path; lock += ".lock";
      std::filesystem::remove(lock, error);
      if (!saved || !logged || !capped) { std::puts("FAIL: scaler failure did not select 4K next launch"); return 1; }
      std::puts("PASS: refused MetalFX scaler selects 4K next launch");
    }
    if (maskResponse || argc == 1) {
      if (!ReactiveProducerWait(native)) return 1;
      const auto zero=ReactiveResult(device.get(),native,0,true);
      const auto full=ReactiveResult(device.get(),native,255,true);
      const auto single=ReactiveResult(device.get(),native,255,false);
      const auto transparency=ReactiveResult(device.get(),native,255,false,false,true);
      const auto absent=ReactiveResult(device.get(),native,0,false,false,false,true);
      const auto reset=ReactiveResult(device.get(),native,0,true,true);
      if (zero.empty() || full.size()!=zero.size() || single.size()!=zero.size() ||
          transparency.size()!=zero.size() || absent.size()!=zero.size() || reset.size()!=zero.size()) return 1;
      double zeroError=0, fullError=0, singleError=0, transparencyError=0, difference=0;
      for (size_t i=0;i<zero.size();++i) {
        if (!std::isfinite(zero[i]) || !std::isfinite(full[i]) || !std::isfinite(single[i]) ||
            !std::isfinite(transparency[i]) || !std::isfinite(absent[i]) || !std::isfinite(reset[i])) return 1;
        zeroError+=std::abs(zero[i]-reset[i]); fullError+=std::abs(full[i]-reset[i]);
        singleError+=std::abs(single[i]-reset[i]); transparencyError+=std::abs(transparency[i]-reset[i]);
        difference+=std::abs(full[i]-zero[i]);
      }
      std::printf("reactive errors against reset: zero=%f full=%f single=%f transparency=%f difference=%f\n",
                  zeroError/zero.size(),fullError/zero.size(),singleError/zero.size(),
                  transparencyError/zero.size(),difference/zero.size());
      // On the M4 the zero/full gap was 0.055 in three identical runs; the
      // missing-assignment control made it zero. Keep a substantial margin.
      constexpr double margin=0.005;
      if (fullError + margin*zero.size() >= zeroError || singleError + margin*zero.size() >= zeroError ||
          transparencyError + margin*zero.size() >= zeroError) return 1;
      if (maskResponse) return 0;
    }
    {
      NSError* error=nil;
      id<MTLComputePipelineState> pipeline=MakeMetalReactiveMaskPipeline(native, &error);
      MTLTextureDescriptor* d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
          width:64 height:64 mipmapped:NO];
      d.storageMode=MTLStorageModeShared; d.usage=MTLTextureUsageShaderRead;
      id<MTLTexture> a=[native newTextureWithDescriptor:d], b=[native newTextureWithDescriptor:d];
      id<MTLBuffer> result=[native newBufferWithLength:64*64 options:MTLResourceStorageModeShared];
      id<MTLCommandQueue> q=[native newCommandQueue]; id<MTLFence> f=[native newFence];
      if (!pipeline || !a || !b || !result || !q || !f) return 2;
      uint8_t av[64*64], bv[64*64];
      for (unsigned i=0;i<64*64;++i) { av[i]=i%2 ? 32 : 180; bv[i]=i%2 ? 210 : 16; }
      [a replaceRegion:MTLRegionMake2D(0,0,64,64) mipmapLevel:0 withBytes:av bytesPerRow:64];
      [b replaceRegion:MTLRegionMake2D(0,0,64,64) mipmapLevel:0 withBytes:bv bytesPerRow:64];
      if (EncodeMetalReactiveMask(native,nil,nil,nil,a,nil)!=a ||
          EncodeMetalReactiveMask(native,nil,nil,nil,nil,b)!=b ||
          EncodeMetalReactiveMask(native,nil,nil,nil,nil,nil)) return 1;
      id<MTLCommandBuffer> cb=[q commandBuffer]; id<MTLBlitCommandEncoder> blit=[cb blitCommandEncoder];
      [blit updateFence:f]; [blit endEncoding];
      id<MTLTexture> combined=EncodeMetalReactiveMask(native,cb,f,pipeline,a,dropTransparency ? nil : b);
      if (!combined) return 1;
      blit=[cb blitCommandEncoder]; [blit waitForFence:f];
      [blit copyFromTexture:combined sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                 sourceSize:MTLSizeMake(64,64,1) toBuffer:result destinationOffset:0
            destinationBytesPerRow:64 destinationBytesPerImage:64*64];
      [blit endEncoding]; [cb commit]; [cb waitUntilCompleted];
      if (cb.status!=MTLCommandBufferStatusCompleted) return 1;
      const auto* observed=static_cast<const uint8_t*>(result.contents);
      for (unsigned i=0;i<64*64;++i) if (observed[i]!=(av[i]>bv[i] ? av[i] : bv[i])) {
        std::puts("reactive and transparency masks were not combined"); return 1;
      }
      std::puts("reactive and transparency mask maximum passed");
    }
    auto backend=MakeMetalBackendForTest(device.get());
    std::printf("MetalFX input scale range: %f .. %f; modes: %u\n",
                [MTLFXTemporalScalerDescriptor supportedInputContentMinScaleForDevice:native],
                [MTLFXTemporalScalerDescriptor supportedInputContentMaxScaleForDevice:native],
                backend->Status().metalfx_modes);
    BackendRequest first, next;
    first.render_size[0]=first.render_size[1]=64; first.output_size[0]=first.output_size[1]=128;
    next=first; next.render_size[0]=next.render_size[1]=48; next.output_size[0]=next.output_size[1]=96;
    next.mode=UpscaleMode::kQuality;
    backend->Request(first);
    if (!Wait(*backend, first, false)) { std::printf("first scaler: %s\n", backend->Status().reason.c_str()); return 2; }
    BackendRequest invalid=first; invalid.mode=UpscaleMode::kUltraPerformance; invalid.render_size[0]=0;
    backend->Prepare(invalid);
    for (int i=0; i<1000 && backend->Status().reason.empty(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (backend->Status().reason.find("empty size") == std::string::npos ||
        backend->Status().reason.find("refused") != std::string::npos || backend->Status().failed || !backend->Ready(first) || backend->PreparedReady(invalid) ||
        (backend->Status().metalfx_modes & (1u << uint32_t(invalid.mode)))) return 1;
    backend->Request(invalid);
    for (int i=0; i<1000 && backend->Status().reason.empty(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (backend->Status().reason.empty() || backend->Status().failed || !backend->Ready(first)) return 1;
    backend->Prepare(next);
    if (!Wait(*backend, next, true) || !backend->Ready(first)) return 2;
    bool targetsCalled = false;
    if (backend->CommitWithTargets(next, [&] { targetsCalled = true; return false; }) ||
        !targetsCalled || !backend->Ready(first) || !backend->PreparedReady(next)) {
      std::puts("FAIL: failed target changed the active or prepared MetalFX scaler");
      return 1;
    }
    targetsCalled = false;
    if (backend->CommitWithTargets(invalid, [&] { targetsCalled = true; return true; }) ||
        targetsCalled || !backend->Ready(first) || !backend->PreparedReady(next)) return 1;
    std::puts("PASS: failed target or missing context keeps the active MetalFX scaler");
    auto queue=device->createCommandQueue(plume::RenderCommandListType::DIRECT);
    auto list=queue ? queue->createCommandList() : nullptr;
    auto* metalList=dynamic_cast<plume::MetalCommandList*>(list.get());
    id<MTLCommandQueue> overwriteQueue=[native newCommandQueue];
    if (!metalList || !overwriteQueue) return 2;

    TemporalInputs mismatch;
    mismatch.render_size[0]=63; mismatch.render_size[1]=64;
    mismatch.output_size[0]=mismatch.output_size[1]=128;
    list->begin();
    id<MTLCommandBuffer> mismatchBuffer=(__bridge id<MTLCommandBuffer>)(void*)metalList->mtl;
    rex::log::LogCaptureSink mismatchLog;
    auto mismatchGuard = rex::GetLogger().AddSink(mismatchLog);
    const bool mismatchAccepted=backend->Upscale(list.get(), mismatch);
    const bool mismatchAcceptedAgain=backend->Upscale(list.get(), mismatch);
    list->end(); queue->executeCommandLists(list.get()); [mismatchBuffer waitUntilCompleted];
    std::vector<rex::log::CapturedMessage> mismatchMessages;
    mismatchLog.CopySince(0, mismatchMessages);
    size_t mismatchWarnings=0;
    for (const auto& message : mismatchMessages)
      if (message.level == rex::log::Level::kWarn && message.text.find("63x64 to 128x128") != std::string::npos &&
          message.text.find("does not match the scaler 64x64 to 128x128") != std::string::npos) ++mismatchWarnings;
    if (mismatchAccepted || mismatchAcceptedAgain || mismatchWarnings != 1 || backend->Status().failed || !backend->Ready(first)) return 1;
    TemporalInputs history;
    if (!MetalTemporalFrameFor(history, false).reset || MetalTemporalFrameFor(history, true).reset) return 1;
    history.reset=true;
    if (!MetalTemporalFrameFor(history, true).reset) return 1;

    list->begin();
    id<MTLCommandBuffer> ownership=(__bridge id<MTLCommandBuffer>)(void*)metalList->mtl;
    const bool retained=ownership.retainedReferences;
    list->end(); queue->executeCommandLists(list.get()); [ownership waitUntilCompleted];
    std::printf("Plume command buffer retains references: %s\n", retained ? "yes" : "no");
    if (retained != expectRetained) return 1;

    auto frame = [&](unsigned size, unsigned outSize, bool race) {
      auto make=[&](plume::RenderFormat format) {
        return device->createTexture(plume::RenderTextureDesc::Texture2D(size,size,1,format));
      };
      auto color=make(plume::RenderFormat::R16G16B16A16_FLOAT);
      auto depth=make(plume::RenderFormat::R32_FLOAT);
      auto motion=make(plume::RenderFormat::R16G16_FLOAT);
      auto reactive=make(plume::RenderFormat::R8_UNORM);
      auto transparency=make(plume::RenderFormat::R8_UNORM);
      auto output=device->createTexture(plume::RenderTextureDesc::Texture2D(outSize,outSize,1,
          plume::RenderFormat::R16G16B16A16_FLOAT,
          OutputFlagsFor(Upscaler::kMetalFx)));
      auto nativeTexture=[](const auto& texture) -> id<MTLTexture> {
        return (__bridge id<MTLTexture>)(void*)plume::GetMetalTexture(texture.get());
      };
      id<MTLTexture> c=nativeTexture(color), d=nativeTexture(depth), m=nativeTexture(motion), o=nativeTexture(output);
      if (!c || !d || !m || !o) return -1.0;
      id<MTLBuffer> red=[native newBufferWithLength:size*size*8 options:MTLResourceStorageModeShared];
      id<MTLBuffer> green=[native newBufferWithLength:size*size*8 options:MTLResourceStorageModeShared];
      id<MTLBuffer> depths=[native newBufferWithLength:size*size*4 options:MTLResourceStorageModeShared];
      id<MTLBuffer> motions=[native newBufferWithLength:size*size*4 options:MTLResourceStorageModeShared];
      id<MTLBuffer> masks=[native newBufferWithLength:size*size options:MTLResourceStorageModeShared];
      id<MTLBuffer> result=[native newBufferWithLength:outSize*outSize*8 options:MTLResourceStorageModeShared];
      if (!red || !green || !depths || !motions || !masks || !reactive || !transparency || !result) return -1.0;
      std::memset(masks.contents,0,size*size);
      for (unsigned i=0; i<size*size; ++i) {
        auto* r=static_cast<_Float16*>(red.contents); auto* g=static_cast<_Float16*>(green.contents);
        r[i*4]=1; r[i*4+1]=0; r[i*4+2]=0; r[i*4+3]=1;
        g[i*4]=0; g[i*4+1]=1; g[i*4+2]=0; g[i*4+3]=1;
        static_cast<float*>(depths.contents)[i]=0.5f;
        static_cast<_Float16*>(motions.contents)[i*2]=0; static_cast<_Float16*>(motions.contents)[i*2+1]=0;
      }
      id<MTLSharedEvent> uploaded=[native newSharedEvent], gate=[native newSharedEvent], finished=[native newSharedEvent];
      if (!uploaded || !gate || !finished) return -1.0;
      list->begin();
      id<MTLCommandBuffer> cb=(__bridge id<MTLCommandBuffer>)(void*)metalList->mtl;
      metalList->checkActiveBlitEncoder();
      id<MTLBlitCommandEncoder> blit=(__bridge id<MTLBlitCommandEncoder>)(void*)metalList->activeBlitEncoder;
      auto upload=[&](id<MTLBlitCommandEncoder> encoder,id<MTLBuffer> source,id<MTLTexture> target,unsigned pitch) {
        [encoder copyFromBuffer:source sourceOffset:0 sourceBytesPerRow:pitch sourceBytesPerImage:pitch*size
                    sourceSize:MTLSizeMake(size,size,1) toTexture:target destinationSlice:0 destinationLevel:0
             destinationOrigin:MTLOriginMake(0,0,0)];
      };
      upload(blit,red,c,size*8); upload(blit,depths,d,size*4); upload(blit,motions,m,size*4);
      if (size == 64) { upload(blit,masks,nativeTexture(reactive),size); upload(blit,masks,nativeTexture(transparency),size); }
      metalList->endOtherEncoders(plume::EncoderType::None); metalList->activeType=plume::EncoderType::None;
      [cb encodeSignalEvent:uploaded value:1]; [cb encodeWaitForEvent:gate value:1];
      TemporalInputs inputs;
      inputs.render_size[0]=inputs.render_size[1]=size; inputs.output_size[0]=inputs.output_size[1]=outSize;
      inputs.color.texture=color.get(); inputs.depth.texture=depth.get(); inputs.motion.texture=motion.get(); inputs.output.texture=output.get();
      if (size == 64) { inputs.mask.texture=reactive.get(); inputs.transparency.texture=transparency.get(); }
      inputs.reset=false;
      if (!backend->Upscale(list.get(), inputs)) {
        std::printf("MetalFX encode refused: %s\n", backend->Status().reason.c_str());
        return -1.0;
      }
      [cb encodeSignalEvent:finished value:1];
      metalList->checkActiveBlitEncoder();
      blit=(__bridge id<MTLBlitCommandEncoder>)(void*)metalList->activeBlitEncoder;
      [blit copyFromTexture:o sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                 sourceSize:MTLSizeMake(outSize,outSize,1) toBuffer:result destinationOffset:0
      destinationBytesPerRow:outSize*8 destinationBytesPerImage:outSize*outSize*8];
      list->end(); queue->executeCommandLists(list.get());
      if (size == 64 && !backend->Commit(next)) {
        gate.signaledValue=1; [cb waitUntilCompleted]; return -1.0;
      }
      id<MTLCommandBuffer> overwrite=[overwriteQueue commandBuffer];
      [overwrite encodeWaitForEvent:uploaded value:1];
      if (!race) [overwrite encodeWaitForEvent:finished value:1];
      id<MTLBlitCommandEncoder> overwriter=[overwrite blitCommandEncoder];
      upload(overwriter,green,c,size*8); [overwriter endEncoding]; [overwrite commit];
      if (race) [overwrite waitUntilCompleted];
      gate.signaledValue=1;
      [cb waitUntilCompleted]; [overwrite waitUntilCompleted];
      if (cb.status != MTLCommandBufferStatusCompleted || overwrite.status != MTLCommandBufferStatusCompleted) return -1.0;
      const auto* pixels=static_cast<const _Float16*>(result.contents);
      return double(pixels[(outSize*(outSize/2)+(outSize/2))*4]);
    };

    // Hold frame one on the GPU while switching contexts, then check its result.
    // The second frame uses the new size and a fresh history.
    const double oldFrame=frame(64,128,badWait);
    if (backend->Ready(first) || !backend->Ready(next)) return 2;
    const double newFrame=frame(48,96,false);
    BackendRequest nativeSize=next;
    nativeSize.output_size[0]=nativeSize.output_size[1]=48;
    nativeSize.mode=UpscaleMode::kNativeAa;
    backend->Prepare(nativeSize);
    if (!Wait(*backend, nativeSize, true) || !backend->Commit(nativeSize)) return 2;
    const double nativeFrame=frame(48,48,false);
    const double nativeNextFrame=frame(48,48,false);
    BackendRequest gameSize=nativeSize;
    gameSize.render_size[0]=gameSize.output_size[0]=3840;
    gameSize.render_size[1]=gameSize.output_size[1]=2160;
    backend->Prepare(gameSize);
    const bool gameSizeReady=Wait(*backend, gameSize, true);
    std::printf("3840x2160 native scaler available: %s\n", gameSizeReady ? "yes" : "no");
    if (!gameSizeReady || !backend->Commit(gameSize)) return 1;
    TemporalInputs missing;
    missing.render_size[0]=missing.output_size[0]=3840;
    missing.render_size[1]=missing.output_size[1]=2160;
    list->begin();
    id<MTLCommandBuffer> missingBuffer=(__bridge id<MTLCommandBuffer>)(void*)metalList->mtl;
    rex::log::LogCaptureSink logCapture;
    auto logGuard = rex::GetLogger().AddSink(logCapture);
    const auto beforeFailure = logCapture.GetLatestSequence();
    const bool missingAccepted=backend->Upscale(list.get(), missing);
    const bool missingAcceptedAgain=backend->Upscale(list.get(), missing);
    backend->Fail("a second, different failure");
    list->end(); queue->executeCommandLists(list.get()); [missingBuffer waitUntilCompleted];
    const auto missingStatus=backend->Status();
    std::vector<rex::log::CapturedMessage> captured;
    logCapture.CopySince(beforeFailure, captured);
    size_t failureLines = 0;
    for (const auto& message : captured)
      if (message.text.find("MetalFX unavailable:") != std::string::npos) ++failureLines;
    if (missingAccepted || missingAcceptedAgain || !missingStatus.failed ||
        missingStatus.reason != "color texture is missing" || failureLines != 1) return 1;
    std::printf("MetalFX first failure preserved; log lines: %zu\n", failureLines);
    backend->Shutdown();
    std::printf("old_red=%f new_red=%f native_red=%f native_next_red=%f bad_wait=%d\n",oldFrame,newFrame,nativeFrame,nativeNextFrame,badWait);
    return !gameSizeReady || oldFrame < 0.8 || newFrame < 0.8 || nativeFrame < 0.8 || nativeNextFrame < 0.8;
  }
}
