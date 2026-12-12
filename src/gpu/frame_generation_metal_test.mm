#include "frame_generation_metal.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <plume_metal.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }

static float Pattern(int x, int y) {
  unsigned a=unsigned(x/4)*1664525u+unsigned(y/4)*1013904223u;
  a^=a>>13; a*=2246822519u; a^=a>>15;
  return float(a&255u)/255.0f;
}

int main(int argc, char** argv) {
  @autoreleasepool {
    constexpr unsigned size=128;
    auto api=plume::CreateMetalInterface();
    auto device=api ? api->createDevice("") : nullptr;
    auto* metal=device ? dynamic_cast<plume::MetalDevice*>(device.get()) : nullptr;
    if (!metal || !metal->mtl) { std::puts("no Metal device"); return 2; }
    id<MTLDevice> native=(__bridge id<MTLDevice>)(void*)metal->mtl;
    auto backend=mcla::gpu::MakeMetalFrameGenerationForTest(device.get());
    if (backend->Status().state!=mcla::gpu::FgBackendState::kAvailable) { std::puts("interpolation unavailable"); return 2; }
    mcla::gpu::FgContextRequest request;
    request.render_size[0]=request.render_size[1]=size;
    request.generation_size[0]=request.generation_size[1]=size;
    if (backend->EstimateContextBytes(request)!=size*size*8) return 1;
    backend->Request(request);
    for (int i=0;i<200 && !backend->Ready(request);++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (!backend->Ready(request)) { std::puts("context unavailable"); return 2; }
    if (backend->Status().context_bytes < size*size*8) return 1;
    auto make=[&](plume::RenderFormat format, plume::RenderTextureFlags flags=plume::RenderTextureFlag::NONE) {
      return device->createTexture(plume::RenderTextureDesc::Texture2D(size,size,1,format,flags));
    };
    auto color=make(plume::RenderFormat::R16G16B16A16_FLOAT);
    auto depth=make(plume::RenderFormat::R32_FLOAT);
    auto motion=make(plume::RenderFormat::R16G16_FLOAT);
    auto output=device->createTexture(plume::RenderTextureDesc::ColorTarget(size,size,
        plume::RenderFormat::R16G16B16A16_FLOAT,{},nullptr,plume::RenderTextureFlag::UNORDERED_ACCESS));
    auto queue=device->createCommandQueue(plume::RenderCommandListType::DIRECT);
    auto list=queue ? queue->createCommandList() : nullptr;
    auto* commands=dynamic_cast<plume::MetalCommandList*>(list.get());
    id<MTLBuffer> c=[native newBufferWithLength:size*size*8 options:MTLResourceStorageModeShared];
    id<MTLBuffer> z=[native newBufferWithLength:size*size*4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> m=[native newBufferWithLength:size*size*4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> result=[native newBufferWithLength:size*size*8 options:MTLResourceStorageModeShared];
    if (!color || !depth || !motion || !output || !commands || !c || !z || !m || !result) return 2;
    auto texture=[](const std::unique_ptr<plume::RenderTexture>& p) -> id<MTLTexture> {
      return (__bridge id<MTLTexture>)(void*)plume::GetMetalTexture(p.get());
    };
    mcla::gpu::FgInputs in;
    in.render_size[0]=in.render_size[1]=size; in.generation_size[0]=in.generation_size[1]=size;
    in.color={color.get(),size,size,plume::RenderFormat::R16G16B16A16_FLOAT};
    in.depth={depth.get(),size,size,plume::RenderFormat::R32_FLOAT};
    in.motion={motion.get(),size,size,plume::RenderFormat::R16G16_FLOAT};
    in.output={output.get(),size,size,plume::RenderFormat::R16G16B16A16_FLOAT};
    const bool resetEveryFrame=argc>1 && std::strcmp(argv[1],"--reset-each-frame")==0;
    if (argc>1 && std::strcmp(argv[1],"--wrong-sign")==0) in.motion_scale[0]=-1;
    if (argc>1 && std::strcmp(argv[1],"--double-scale")==0) in.motion_scale[0]=2;
    for (unsigned frame=0;frame<9;++frame) {
      auto* cp=static_cast<_Float16*>(c.contents); auto* zp=static_cast<float*>(z.contents);
      auto* mp=static_cast<_Float16*>(m.contents);
      for (unsigned y=0;y<size;++y) for (unsigned x=0;x<size;++x) {
        unsigned i=y*size+x;
        cp[4*i]=Pattern(int(x)-int(frame)*8,int(y));
        cp[4*i+1]=cp[4*i+2]=0; cp[4*i+3]=1; zp[i]=0.5f; mp[2*i]=-8; mp[2*i+1]=0;
      }
      list->begin();
      id<MTLCommandBuffer> cb=(__bridge id<MTLCommandBuffer>)(void*)commands->mtl;
      commands->checkActiveBlitEncoder();
      id<MTLBlitCommandEncoder> blit=(__bridge id<MTLBlitCommandEncoder>)(void*)commands->activeBlitEncoder;
      auto upload=[&](id<MTLBuffer> source,id<MTLTexture> target,NSUInteger pitch) {
        [blit copyFromBuffer:source sourceOffset:0 sourceBytesPerRow:pitch sourceBytesPerImage:pitch*size
                 sourceSize:MTLSizeMake(size,size,1) toTexture:target destinationSlice:0 destinationLevel:0
          destinationOrigin:MTLOriginMake(0,0,0)];
      };
      upload(c,texture(color),size*8); upload(z,texture(depth),size*4); upload(m,texture(motion),size*4);
      in.frame_id=frame; in.reset=frame==0 || frame==4 || resetEveryFrame;
      if (frame==0) {
        in.render_size[0]=size-1;
        if (backend->Generate(list.get(),in) || backend->Status().failed) return 1;
        in.render_size[0]=size;
      }
      if (!backend->Generate(list.get(),in)) { std::puts("generation refused"); return 1; }
      commands->checkActiveBlitEncoder();
      blit=(__bridge id<MTLBlitCommandEncoder>)(void*)commands->activeBlitEncoder;
      [blit copyFromTexture:texture(output) sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                 sourceSize:MTLSizeMake(size,size,1) toBuffer:result destinationOffset:0 destinationBytesPerRow:size*8
        destinationBytesPerImage:size*size*8];
      list->end(); queue->executeCommandLists(list.get()); [cb waitUntilCompleted];
      if (cb.status!=MTLCommandBufferStatusCompleted) { std::puts("GPU command failed"); return 1; }
      const auto* p=static_cast<const _Float16*>(result.contents); double error=0;
      for (unsigned y=0;y<size;++y) for (unsigned x=0;x<size;++x) {
        const float v=p[4*(y*size+x)]; if (!std::isfinite(v)) return 1;
        const int shift=frame==4 ? 0 : 4;
        error+=std::abs(v-Pattern(int(x)-int(frame)*8+shift,int(y)));
      }
      std::printf("frame=%u known-answer error=%.2f\n",frame,error);
      // The correct vector measured under 60; wrong sign and doubled scale exceed 600.
      if ((frame==3 || frame==4 || frame==8) && error>200) return 1;
    }
    auto changed=request;
    changed.render_size[0]=size/2;
    backend->Request(changed);
    for (int i=0;i<200 && !backend->Ready(changed);++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (!backend->Ready(changed)) { std::puts("resized context unavailable"); return 1; }
    list->begin();
    id<MTLCommandBuffer> changedBuffer=(__bridge id<MTLCommandBuffer>)(void*)commands->mtl;
    if (backend->Generate(list.get(),in) || backend->Status().failed) return 1;
    list->end(); queue->executeCommandLists(list.get());
    [changedBuffer waitUntilCompleted];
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
