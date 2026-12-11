#include <plume_metal.h>
#include "metal_temporal_plan.h"
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }

int main(int argc, char** argv) {
  @autoreleasepool {
    const bool fault = argc == 2 && std::string(argv[1]) == "--bad-motion";
    if (argc > 2 || (argc == 2 && !fault)) return 2;
    mcla::gpu::TemporalInputs contract;
    contract.motion_scale[0]=2; contract.motion_scale[1]=3; contract.jitter[0]=0.25f; contract.jitter[1]=-0.5f; contract.reset=true;
    const auto mapped=mcla::gpu::MetalTemporalFrameFor(contract);
    if (mapped.motion_x!=2 || mapped.motion_y!=3 || mapped.jitter_x!=0.25f || mapped.jitter_y!=-0.5f || !mapped.reset) return 2;
    auto api = plume::CreateMetalInterface();
    auto device = api ? api->createDevice("") : nullptr;
    auto* metal = device ? dynamic_cast<plume::MetalDevice*>(device.get()) : nullptr;
    if (!metal || !metal->mtl) { std::puts("no Plume Metal device"); return 2; }
    id<MTLDevice> native = (__bridge id<MTLDevice>)(void*)metal->mtl;
    if (![MTLFXTemporalScalerDescriptor supportsDevice:native]) { std::puts("MetalFX unsupported"); return 2; }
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
    id<MTLCommandQueue> queue=[native newCommandQueue];
    id<MTLBuffer> colorData=[native newBufferWithLength:64*64*8 options:MTLResourceStorageModeShared];
    id<MTLBuffer> depthData=[native newBufferWithLength:64*64*4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> motionData=[native newBufferWithLength:64*64*4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> result=[native newBufferWithLength:128*128*8 options:MTLResourceStorageModeShared];
    if (!fence || !queue || !colorData || !depthData || !motionData || !result) { std::puts("allocation failed"); return 2; }
    auto run = [&](bool bad) {
      double error=0;
      for (int frame=0; frame<12; ++frame) {
        auto* c=static_cast<_Float16*>(colorData.contents);
        auto* d=static_cast<float*>(depthData.contents);
        auto* m=static_cast<_Float16*>(motionData.contents);
        for (unsigned y=0; y<64; ++y) for (unsigned x=0; x<64; ++x) {
          const unsigned i=y*64+x;
          const bool inside=x>=unsigned(8+frame) && x<unsigned(24+frame) && y>=16 && y<48;
          c[i*4]=inside ? 1 : 0; c[i*4+1]=inside ? 0 : 1; c[i*4+2]=0; c[i*4+3]=1;
          d[i]=0.5f; m[i*2]=inside ? (bad ? 1 : -1) : 0; m[i*2+1]=0;
        }
        id<MTLCommandBuffer> cb=[queue commandBuffer];
        id<MTLBlitCommandEncoder> blit=[cb blitCommandEncoder];
        auto upload = [&](id<MTLBuffer> source, id<MTLTexture> target, NSUInteger pitch) {
          [blit copyFromBuffer:source sourceOffset:0 sourceBytesPerRow:pitch sourceBytesPerImage:pitch*64
                   sourceSize:MTLSizeMake(64,64,1) toTexture:target destinationSlice:0 destinationLevel:0
            destinationOrigin:MTLOriginMake(0,0,0)];
        };
        upload(colorData,scaler.colorTexture,64*8); upload(depthData,scaler.depthTexture,64*4); upload(motionData,scaler.motionTexture,64*4);
        [blit updateFence:fence]; [blit endEncoding];
        mcla::gpu::TemporalInputs inputs;
        inputs.reset = frame == 0;
        const auto plan = mcla::gpu::MetalTemporalFrameFor(inputs);
        scaler.motionVectorScaleX=plan.motion_x; scaler.motionVectorScaleY=plan.motion_y;
        scaler.jitterOffsetX=plan.jitter_x; scaler.jitterOffsetY=plan.jitter_y; scaler.reset=plan.reset;
        [scaler encodeToCommandBuffer:cb];
        blit=[cb blitCommandEncoder]; [blit waitForFence:fence];
        [blit copyFromTexture:scaler.outputTexture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                   sourceSize:MTLSizeMake(128,128,1) toBuffer:result destinationOffset:0 destinationBytesPerRow:128*8
          destinationBytesPerImage:128*128*8];
        [blit endEncoding]; [cb commit]; [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) return -1.0;
        const auto* pixels=static_cast<const _Float16*>(result.contents);
        if (frame>=2) for (unsigned y=32;y<96;++y) for (unsigned x=0;x<128;++x) {
          const bool inside=x>=unsigned(2*(8+frame)) && x<unsigned(2*(24+frame));
          error+=std::abs(float(pixels[(y*128+x)*4])-(inside ? 1.0 : 0.0));
        }
      }
      return error;
    };
    const double reference=run(false), measured=run(fault);
    std::printf("reference_error=%f measured_error=%f fault=%d\n",reference,measured,fault);
    return !std::isfinite(reference) || !std::isfinite(measured) || reference < 0 || measured < 0 ||
           reference > 1640 || measured > reference*1.12;
  }
}
