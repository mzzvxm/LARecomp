#include "frame_generation_metal.h"
#include "metal_frame_generation_history.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <plume_metal.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }

static float Pattern(int x, int y) {
  unsigned a=unsigned(x/4)*1664525u+unsigned(y/4)*1013904223u;
  a^=a>>13; a*=2246822519u; a^=a>>15;
  return float(a&255u)/255.0f;
}

int main(int argc, char** argv) {
  @autoreleasepool {
    bool ratioThreeToTwo=false, resetEveryFrame=false;
    float motionScale=1;
    for (int i=1;i<argc;++i) {
      if (std::strcmp(argv[i],"--ratio-3-2")==0) ratioThreeToTwo=true;
      if (std::strcmp(argv[i],"--reset-each-frame")==0) resetEveryFrame=true;
      if (std::strcmp(argv[i],"--wrong-sign")==0) motionScale=-1;
      if (std::strcmp(argv[i],"--double-scale")==0) motionScale=2;
    }
    constexpr unsigned render=64;
    const unsigned size=ratioThreeToTwo ? 96 : 128;
    const int movement=ratioThreeToTwo ? 6 : 8;
    auto api=plume::CreateMetalInterface();
    auto device=api ? api->createDevice("") : nullptr;
    auto* metal=device ? dynamic_cast<plume::MetalDevice*>(device.get()) : nullptr;
    if (!metal || !metal->mtl) { std::puts("no Metal device"); return 2; }
    id<MTLDevice> native=(__bridge id<MTLDevice>)(void*)metal->mtl;
    if (![MTLFXFrameInterpolatorDescriptor supportsDevice:native]) {
      std::puts("SKIPPED: the device does not support MetalFX frame interpolation");
      return 0;
    }
    auto backend=mcla::gpu::MakeMetalFrameGenerationForTest(device.get());
    if (backend->Status().state!=mcla::gpu::FgBackendState::kAvailable) { std::puts("interpolation unavailable"); return 2; }
    mcla::gpu::FgContextRequest request;
    request.render_size[0]=request.render_size[1]=render;
    request.generation_size[0]=request.generation_size[1]=size;
    auto invalid=request;
    invalid.render_size[0]=0;
    backend->Request(invalid);
    for (int i=0;i<200 && !backend->Status().failed;++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    auto failed=backend->Status();
    if (!failed.failed || failed.reason.empty() || backend->Ready(invalid)) {
      std::puts("context creation failure was not reported"); return 1;
    }
    backend->Request(request);
    if (backend->Ready(request) || !backend->Status().failed) return 1;
    backend->ResetFailure();
    if (backend->Status().failed || backend->Status().state!=mcla::gpu::FgBackendState::kAvailable) return 1;
    if (backend->EstimateContextBytes(request)!=size*size*8) return 1;
    backend->Request(request);
    for (int i=0;i<200 && !backend->Ready(request);++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (!backend->Ready(request)) { std::puts("context unavailable"); return 2; }
    if (backend->Status().context_bytes < size*size*8) return 1;
    auto make=[&](unsigned extent, plume::RenderFormat format, plume::RenderTextureFlags flags=plume::RenderTextureFlag::NONE) {
      return device->createTexture(plume::RenderTextureDesc::Texture2D(extent,extent,1,format,flags));
    };
    auto color=make(size,plume::RenderFormat::R16G16B16A16_FLOAT);
    auto depth=make(render,plume::RenderFormat::R32_FLOAT);
    auto motion=make(render,plume::RenderFormat::R16G16_FLOAT);
    auto output=device->createTexture(plume::RenderTextureDesc::ColorTarget(size,size,
        plume::RenderFormat::R16G16B16A16_FLOAT,{},nullptr,plume::RenderTextureFlag::UNORDERED_ACCESS));
    auto queue=device->createCommandQueue(plume::RenderCommandListType::DIRECT);
    auto list=queue ? queue->createCommandList() : nullptr;
    auto* commands=dynamic_cast<plume::MetalCommandList*>(list.get());
    id<MTLBuffer> c=[native newBufferWithLength:size*size*8 options:MTLResourceStorageModeShared];
    id<MTLBuffer> z=[native newBufferWithLength:render*render*4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> m=[native newBufferWithLength:render*render*4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> result=[native newBufferWithLength:size*size*8 options:MTLResourceStorageModeShared];
    if (!color || !depth || !motion || !output || !commands || !c || !z || !m || !result) return 2;
    auto texture=[](const std::unique_ptr<plume::RenderTexture>& p) -> id<MTLTexture> {
      return (__bridge id<MTLTexture>)(void*)plume::GetMetalTexture(p.get());
    };
    mcla::gpu::FgInputs in;
    in.render_size[0]=in.render_size[1]=render; in.generation_size[0]=in.generation_size[1]=size;
    in.color={color.get(),size,size,plume::RenderFormat::R16G16B16A16_FLOAT};
    in.depth={depth.get(),render,render,plume::RenderFormat::R32_FLOAT};
    in.motion={motion.get(),render,render,plume::RenderFormat::R16G16_FLOAT};
    in.output={output.get(),size,size,plume::RenderFormat::R16G16B16A16_FLOAT};
    in.motion_scale[0]=motionScale;
    for (unsigned frame=0;frame<9;++frame) {
      auto* cp=static_cast<_Float16*>(c.contents); auto* zp=static_cast<float*>(z.contents);
      auto* mp=static_cast<_Float16*>(m.contents);
      for (unsigned y=0;y<size;++y) for (unsigned x=0;x<size;++x) {
        unsigned i=y*size+x;
        cp[4*i]=Pattern(int(x)-int(frame)*movement,int(y));
        cp[4*i+1]=cp[4*i+2]=0; cp[4*i+3]=1;
      }
      for (unsigned i=0;i<render*render;++i) { zp[i]=0.5f; mp[2*i]=-4; mp[2*i+1]=0; }
      list->begin();
      id<MTLCommandBuffer> cb=(__bridge id<MTLCommandBuffer>)(void*)commands->mtl;
      commands->checkActiveBlitEncoder();
      id<MTLBlitCommandEncoder> blit=(__bridge id<MTLBlitCommandEncoder>)(void*)commands->activeBlitEncoder;
      auto upload=[&](id<MTLBuffer> source,id<MTLTexture> target,NSUInteger pitch,unsigned extent) {
        [blit copyFromBuffer:source sourceOffset:0 sourceBytesPerRow:pitch sourceBytesPerImage:pitch*extent
                 sourceSize:MTLSizeMake(extent,extent,1) toTexture:target destinationSlice:0 destinationLevel:0
          destinationOrigin:MTLOriginMake(0,0,0)];
      };
      upload(c,texture(color),size*8,size); upload(z,texture(depth),render*4,render); upload(m,texture(motion),render*4,render);
      in.frame_id=frame; in.reset=frame==0 || frame==4 || resetEveryFrame;
      if (frame==0) {
        in.render_size[0]=render-1;
        if (backend->Generate(list.get(),in) || backend->Status().failed) return 1;
        in.render_size[0]=render;
      }
      if (!backend->Generate(list.get(),in)) { std::puts("generation refused"); return 1; }
      commands->checkActiveBlitEncoder();
      blit=(__bridge id<MTLBlitCommandEncoder>)(void*)commands->activeBlitEncoder;
      [blit copyFromTexture:texture(output) sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                 sourceSize:MTLSizeMake(size,size,1) toBuffer:result destinationOffset:0 destinationBytesPerRow:size*8
        destinationBytesPerImage:size*size*8];
      list->end(); queue->executeCommandLists(list.get()); [cb waitUntilCompleted];
      if (cb.status!=MTLCommandBufferStatusCompleted) { std::puts("GPU command failed"); return 1; }
      const auto* p=static_cast<const _Float16*>(result.contents); double error=0, midpointError=0;
      for (unsigned y=0;y<size;++y) for (unsigned x=0;x<size;++x) {
        const float v=p[4*(y*size+x)]; if (!std::isfinite(v)) return 1;
        const unsigned sinceReset=frame < 4 ? frame : frame-4;
        const int shift=sinceReset < mcla::gpu::MetalFrameGenerationHistory::kSuppressedFrames ? 0 : movement/2;
        error+=std::abs(v-Pattern(int(x)-int(frame)*movement+shift,int(y)));
        midpointError+=std::abs(v-Pattern(int(x)-int(frame)*movement+movement/2,int(y)));
      }
      std::printf("frame=%u known-answer error=%.2f\n",frame,error);
      // Both correct ratios measured under 110; the planted faults exceeded 275.
      // A fresh context may begin interpolating one frame sooner than a history reset.
      if (error>200 && !(frame+1==mcla::gpu::MetalFrameGenerationHistory::kSuppressedFrames && midpointError<=200)) return 1;
    }
    auto changed=request;
    changed.render_size[0]=render/2;
    backend->Request(changed);
    for (int i=0;i<200 && !backend->Ready(changed);++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (!backend->Ready(changed)) { std::puts("resized context unavailable"); return 1; }
    list->begin();
    id<MTLCommandBuffer> changedBuffer=(__bridge id<MTLCommandBuffer>)(void*)commands->mtl;
    if (backend->Generate(list.get(),in) || backend->Status().failed) return 1;
    list->end(); queue->executeCommandLists(list.get());
    [changedBuffer waitUntilCompleted];
    // The first frame at a new size must contain the new scene, not old history.
    constexpr unsigned half=64;
    changed.generation_size[0]=changed.generation_size[1]=half;
    changed.render_size[0]=changed.render_size[1]=half;
    backend->Request(changed);
    for (int i=0;i<200 && !backend->Ready(changed);++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (!backend->Ready(changed)) return 1;
    auto small=[&](plume::RenderFormat format, plume::RenderTextureFlags flags=plume::RenderTextureFlag::NONE) {
      return device->createTexture(plume::RenderTextureDesc::Texture2D(half,half,1,format,flags));
    };
    auto smallColor=small(plume::RenderFormat::R16G16B16A16_FLOAT);
    auto smallDepth=small(plume::RenderFormat::R32_FLOAT);
    auto smallMotion=small(plume::RenderFormat::R16G16_FLOAT);
    auto smallOutput=device->createTexture(plume::RenderTextureDesc::ColorTarget(half,half,
        plume::RenderFormat::R16G16B16A16_FLOAT,{},nullptr,plume::RenderTextureFlag::UNORDERED_ACCESS));
    id<MTLBuffer> smallPixels=[native newBufferWithLength:half*half*8 options:MTLResourceStorageModeShared];
    id<MTLBuffer> smallReadback=[native newBufferWithLength:half*half*8 options:MTLResourceStorageModeShared];
    id<MTLBuffer> smallAux=[native newBufferWithLength:half*half*4 options:MTLResourceStorageModeShared];
    if (!smallColor || !smallDepth || !smallMotion || !smallOutput || !smallPixels || !smallReadback || !smallAux) return 1;
    std::memset(smallAux.contents,0,half*half*4);
    auto* pixels=static_cast<_Float16*>(smallPixels.contents);
    for (unsigned i=0;i<half*half;++i) { pixels[4*i]=0; pixels[4*i+1]=0.75f; pixels[4*i+2]=0; pixels[4*i+3]=1; }
    auto resized=in;
    resized.render_size[0]=resized.render_size[1]=half;
    resized.generation_size[0]=resized.generation_size[1]=half;
    resized.color={smallColor.get(),half,half,plume::RenderFormat::R16G16B16A16_FLOAT};
    resized.depth={smallDepth.get(),half,half,plume::RenderFormat::R32_FLOAT};
    resized.motion={smallMotion.get(),half,half,plume::RenderFormat::R16G16_FLOAT};
    resized.output={smallOutput.get(),half,half,plume::RenderFormat::R16G16B16A16_FLOAT};
    // A new context must clear history even when the caller does not request it.
    resized.frame_id=0; resized.reset=false;
    list->begin();
    id<MTLCommandBuffer> resizedBuffer=(__bridge id<MTLCommandBuffer>)(void*)commands->mtl;
    commands->checkActiveBlitEncoder();
    id<MTLBlitCommandEncoder> resizedBlit=(__bridge id<MTLBlitCommandEncoder>)(void*)commands->activeBlitEncoder;
    [resizedBlit copyFromBuffer:smallPixels sourceOffset:0 sourceBytesPerRow:half*8 sourceBytesPerImage:half*half*8
                    sourceSize:MTLSizeMake(half,half,1) toTexture:texture(smallColor) destinationSlice:0
              destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,0)];
    for (id<MTLTexture> target in @[texture(smallDepth),texture(smallMotion)])
      [resizedBlit copyFromBuffer:smallAux sourceOffset:0 sourceBytesPerRow:half*4 sourceBytesPerImage:half*half*4
                      sourceSize:MTLSizeMake(half,half,1) toTexture:target destinationSlice:0
                destinationLevel:0 destinationOrigin:MTLOriginMake(0,0,0)];
    if (!backend->Generate(list.get(),resized)) return 1;
    commands->checkActiveBlitEncoder();
    resizedBlit=(__bridge id<MTLBlitCommandEncoder>)(void*)commands->activeBlitEncoder;
    [resizedBlit copyFromTexture:texture(smallOutput) sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                     sourceSize:MTLSizeMake(half,half,1) toBuffer:smallReadback destinationOffset:0
         destinationBytesPerRow:half*8 destinationBytesPerImage:half*half*8];
    list->end(); queue->executeCommandLists(list.get()); [resizedBuffer waitUntilCompleted];
    if (resizedBuffer.status!=MTLCommandBufferStatusCompleted) return 1;
    const auto* observed=static_cast<const _Float16*>(smallReadback.contents);
    for (unsigned i=0;i<half*half;++i)
      if (std::abs(float(observed[4*i]))>0.05f || std::abs(float(observed[4*i+1])-0.75f)>0.05f ||
          std::abs(float(observed[4*i+2]))>0.05f) { std::puts("resized frame has stale or wrong pixels"); return 1; }
    std::puts("resized frame matches the new scene");
    backend->Request(request);
    for (int i=0;i<200 && !backend->Ready(request);++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (!backend->Ready(request)) { std::puts("restored context unavailable"); return 1; }
    list->begin();
    id<MTLCommandBuffer> finalBuffer=(__bridge id<MTLCommandBuffer>)(void*)commands->mtl;
    in.frame_id=9; in.reset=true;
    if (!backend->Generate(list.get(),in)) return 1;
    in.color.format=plume::RenderFormat::R32_FLOAT;
    if (backend->Generate(list.get(),in) || !backend->Status().failed) return 1;
    list->end(); queue->executeCommandLists(list.get());
    [finalBuffer waitUntilCompleted];
    backend->Shutdown();
    return 0;
  }
}
