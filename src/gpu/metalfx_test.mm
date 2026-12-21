#include <plume_metal.h>
#include "metal_external_work.h"
#include "metal_external_lifetime.h"
#include "metal_temporal_plan.h"
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <dlfcn.h>
#include <memory>
#include <new>
#include <string>

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }

static void Anchor() {}
static bool OwnsAllocationFunctions() {
  Dl_info self{}, allocate{}, release{};
  auto* newFunction = static_cast<void* (*)(std::size_t)>(&::operator new);
  auto* deleteFunction = static_cast<void (*)(void*) noexcept>(&::operator delete);
  return dladdr(reinterpret_cast<void*>(&Anchor), &self) &&
         dladdr(reinterpret_cast<void*>(newFunction), &allocate) && allocate.dli_fbase == self.dli_fbase &&
         dladdr(reinterpret_cast<void*>(deleteFunction), &release) && release.dli_fbase == self.dli_fbase;
}

int main(int argc, char** argv) {
  if (!OwnsAllocationFunctions()) {
    std::puts("operator new and delete are not this executable's own: link the SDK's host allocator");
    return 2;
  }
  @autoreleasepool {
    const bool fault = argc == 2 && std::string(argv[1]) == "--bad-motion";
    const bool badSync = argc == 2 && std::string(argv[1]) == "--bad-sync";
    const bool badRetirement = argc == 2 && std::string(argv[1]) == "--bad-retirement";
    const bool jitterX = argc == 2 && std::string(argv[1]) == "--bad-jitter-x";
    const bool jitterY = argc == 2 && std::string(argv[1]) == "--bad-jitter-y";
    const bool jitterTest = jitterX || jitterY || (argc == 2 && std::string(argv[1]) == "--jitter");
    if (argc > 2 || (argc == 2 && !fault && !badSync && !badRetirement && !jitterTest)) return 2;
    auto api = plume::CreateMetalInterface();
    auto device = api ? api->createDevice("") : nullptr;
    auto* metal = device ? dynamic_cast<plume::MetalDevice*>(device.get()) : nullptr;
    if (!metal || !metal->mtl) { std::puts("no Plume Metal device"); return 2; }
    id<MTLDevice> native = (__bridge id<MTLDevice>)(void*)metal->mtl;
    if (![MTLFXTemporalScalerDescriptor supportsDevice:native]) {
      std::puts("SKIPPED: the device does not support MetalFX temporal scaling");
      return 0;
    }
    MTLFXTemporalScalerDescriptor* desc = [[MTLFXTemporalScalerDescriptor alloc] init];
    desc.inputWidth=64; desc.inputHeight=64; desc.outputWidth=128; desc.outputHeight=128;
    desc.colorTextureFormat=MTLPixelFormatRGBA16Float; desc.depthTextureFormat=MTLPixelFormatR32Float;
    desc.motionTextureFormat=MTLPixelFormatRG16Float; desc.outputTextureFormat=MTLPixelFormatRGBA16Float;
    desc.autoExposureEnabled=YES;
    id<MTLFXTemporalScaler> scaler = [desc newTemporalScalerWithDevice:native];
    if (!scaler) { std::puts("scaler creation failed"); return 2; }
    auto make = [&](unsigned size, plume::RenderFormat format, plume::RenderTextureFlags flags = plume::RenderTextureFlag::NONE) {
      return device->createTexture(plume::RenderTextureDesc::Texture2D(size, size, 1, format, flags));
    };
    auto color=make(64,plume::RenderFormat::R16G16B16A16_FLOAT);
    auto depth=make(64,plume::RenderFormat::R32_FLOAT);
    auto motion=make(64,plume::RenderFormat::R16G16_FLOAT);
    auto output=device->createTexture(plume::RenderTextureDesc::ColorTarget(128,128,
        plume::RenderFormat::R16G16B16A16_FLOAT, {}, nullptr, plume::RenderTextureFlag::UNORDERED_ACCESS));
    auto get = [](const std::unique_ptr<plume::RenderTexture>& texture) -> id<MTLTexture> {
      return (__bridge id<MTLTexture>)(void*)plume::GetMetalTexture(texture.get());
    };
    scaler.colorTexture=get(color); scaler.depthTexture=get(depth); scaler.motionTexture=get(motion); scaler.outputTexture=get(output);
    if (!scaler.colorTexture || !scaler.depthTexture || !scaler.motionTexture || !scaler.outputTexture) { std::puts("missing native texture"); return 2; }
    if ((scaler.colorTexture.usage & scaler.colorTextureUsage) != scaler.colorTextureUsage ||
        (scaler.depthTexture.usage & scaler.depthTextureUsage) != scaler.depthTextureUsage ||
        (scaler.motionTexture.usage & scaler.motionTextureUsage) != scaler.motionTextureUsage) {
      std::puts("input texture usage does not meet MetalFX requirements"); return 2;
    }
    if ((scaler.outputTexture.usage & scaler.outputTextureUsage) != scaler.outputTextureUsage) {
      std::printf("output usage=%lu required=%lu\n", (unsigned long)scaler.outputTexture.usage, (unsigned long)scaler.outputTextureUsage);
      return 2;
    }
    scaler.depthReversed=YES;
    id<MTLFence> fence=[native newFence]; scaler.fence=fence;
    auto queue=device->createCommandQueue(plume::RenderCommandListType::DIRECT);
    auto list=queue ? queue->createCommandList() : nullptr;
    auto* metalList=dynamic_cast<plume::MetalCommandList*>(list.get());
    id<MTLBuffer> colorData=[native newBufferWithLength:64*64*8 options:MTLResourceStorageModeShared];
    id<MTLBuffer> depthData=[native newBufferWithLength:64*64*4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> motionData=[native newBufferWithLength:64*64*4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> result=[native newBufferWithLength:128*128*8 options:MTLResourceStorageModeShared];
    if (!fence || !metalList || !colorData || !depthData || !motionData || !result) { std::puts("allocation failed"); return 2; }
    auto run = [&](bool bad) {
      double error=0;
      for (int frame=0; frame<12; ++frame) {
        const float jx = frame % 2 ? 0.375f : -0.375f;
        const float jy = (frame / 2) % 2 ? 0.375f : -0.375f;
        auto* c=static_cast<_Float16*>(colorData.contents);
        auto* d=static_cast<float*>(depthData.contents);
        auto* m=static_cast<_Float16*>(motionData.contents);
        for (unsigned y=0; y<64; ++y) for (unsigned x=0; x<64; ++x) {
          const unsigned i=y*64+x;
          const bool inside=x>=unsigned(8+frame) && x<unsigned(24+frame) && y>=16 && y<48;
          const float pattern = std::clamp((float(x) + 0.5f - jx - 16.5f) * 0.5f + 0.5f, 0.0f, 1.0f) *
                                std::clamp((float(y) + 0.5f - jy - 16.5f) * 0.5f + 0.5f, 0.0f, 1.0f);
          c[i*4]=jitterTest ? pattern : (inside ? 1 : 0); c[i*4+1]=inside ? 0 : 1; c[i*4+2]=0; c[i*4+3]=1;
          d[i]=0.5f; m[i*2]=!jitterTest && inside ? (bad ? 1 : -1) : 0; m[i*2+1]=0;
        }
        list->begin();
        id<MTLCommandBuffer> cb=(__bridge id<MTLCommandBuffer>)(void*)metalList->mtl;
        __weak NSObject* weakRetired;
        @autoreleasepool {
          NSObject* retired=[NSObject new];
          weakRetired=retired;
          if (!badRetirement) {
            mcla::gpu::KeepMetalResourcesUntilCompleted(cb, @[retired, scaler, fence,
                scaler.colorTexture, scaler.depthTexture, scaler.motionTexture, scaler.outputTexture]);
          }
        }
        if (!weakRetired) {
          std::puts("external resources retired before completion");
          list->end(); queue->executeCommandLists(list.get()); [cb waitUntilCompleted];
          return -1.0;
        }
        metalList->checkActiveBlitEncoder();
        id<MTLBlitCommandEncoder> blit=(__bridge id<MTLBlitCommandEncoder>)(void*)metalList->activeBlitEncoder;
        auto upload = [&](id<MTLBuffer> source, id<MTLTexture> target, NSUInteger pitch) {
          [blit copyFromBuffer:source sourceOffset:0 sourceBytesPerRow:pitch sourceBytesPerImage:pitch*64
                   sourceSize:MTLSizeMake(64,64,1) toTexture:target destinationSlice:0 destinationLevel:0
            destinationOrigin:MTLOriginMake(0,0,0)];
        };
        upload(colorData,scaler.colorTexture,64*8); upload(depthData,scaler.depthTexture,64*4); upload(motionData,scaler.motionTexture,64*4);
        auto* nativeFence=(MTL::Fence*)(__bridge void*)fence;
        if (badSync) {
          metalList->endOtherEncoders(plume::EncoderType::None);
          metalList->activeType=plume::EncoderType::None;
          metalList->fenceSlots.update[plume::COPY]=-1;
        }
        if (!mcla::gpu::BeginMetalExternalWork(metalList, nativeFence)) return -1.0;
        if (metalList->fenceSlots.wait[plume::COPY][plume::COPY] < 0) {
          std::puts("missing producer fence dependency");
          list->end(); queue->executeCommandLists(list.get()); [cb waitUntilCompleted];
          return -1.0;
        }
        mcla::gpu::TemporalInputs inputs;
        inputs.reset = frame == 0;
        if (jitterTest) { inputs.jitter[0] = bad && jitterX ? -jx : jx; inputs.jitter[1] = bad && jitterY ? -jy : jy; }
        const auto plan = mcla::gpu::MetalTemporalFrameFor(inputs);
        scaler.motionVectorScaleX=plan.motion_x; scaler.motionVectorScaleY=plan.motion_y;
        scaler.jitterOffsetX=plan.jitter_x; scaler.jitterOffsetY=plan.jitter_y; scaler.reset=plan.reset;
        [scaler encodeToCommandBuffer:cb];
        mcla::gpu::EndMetalExternalWork(metalList, nativeFence);
        metalList->checkActiveBlitEncoder();
        blit=(__bridge id<MTLBlitCommandEncoder>)(void*)metalList->activeBlitEncoder;
        [blit copyFromTexture:scaler.outputTexture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                   sourceSize:MTLSizeMake(128,128,1) toBuffer:result destinationOffset:0 destinationBytesPerRow:128*8
          destinationBytesPerImage:128*128*8];
        list->end(); queue->executeCommandLists(list.get()); [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) return -1.0;
        if (weakRetired) { std::puts("external resources retained after completion"); return -1.0; }
        const auto* pixels=static_cast<const _Float16*>(result.contents);
        if (frame>=2) for (unsigned y=32;y<96;++y) for (unsigned x=0;x<128;++x) {
          const bool inside=x>=unsigned(2*(8+frame)) && x<unsigned(2*(24+frame));
          const float expected = std::clamp(((float(x) + 0.5f) / 2 - 16.5f) * 0.5f + 0.5f, 0.0f, 1.0f) *
                                 std::clamp(((float(y) + 0.5f) / 2 - 16.5f) * 0.5f + 0.5f, 0.0f, 1.0f);
          error+=std::abs(float(pixels[(y*128+x)*4])-(jitterTest ? expected : (inside ? 1.0 : 0.0)));
        }
      }
      return error;
    };
    const double reference=run(false), measured=run(fault || jitterX || jitterY);
    std::printf("reference_error=%f measured_error=%f fault=%d\n",reference,measured,fault);
    return !std::isfinite(reference) || !std::isfinite(measured) || reference < 0 || measured < 0 ||
           reference > (jitterTest ? 600 : 1640) || measured > reference*(jitterTest ? 1.25 : 1.12);
  }
}
