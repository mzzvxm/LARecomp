#pragma once

#import <Metal/Metal.h>

namespace mcla::gpu {

// MetalFX has one history-rejection mask; preserve either of the two masks
// supplied to the other temporal upscalers by taking their per-pixel maximum.
inline id<MTLComputePipelineState> MakeMetalReactiveMaskPipeline(id<MTLDevice> device, NSError** error) {
  NSString* source = @"#include <metal_stdlib>\n"
      "using namespace metal;\n"
      "kernel void combine(texture2d<float, access::read> a [[texture(0)]], "
      "texture2d<float, access::read> b [[texture(1)]], texture2d<float, access::write> o [[texture(2)]], "
      "uint2 p [[thread_position_in_grid]]) { if (p.x < o.get_width() && p.y < o.get_height()) "
      "o.write(float4(max(a.read(p).r, b.read(p).r)), p); }";
  id<MTLLibrary> library = [device newLibraryWithSource:source options:nil error:error];
  if (!library) return nil;
  id<MTLFunction> function = [library newFunctionWithName:@"combine"];
  return function ? [device newComputePipelineStateWithFunction:function error:error] : nil;
}

inline id<MTLTexture> EncodeMetalReactiveMask(id<MTLDevice> device, id<MTLCommandBuffer> cb,
                                              id<MTLFence> fence, id<MTLComputePipelineState> pipeline,
                                              id<MTLTexture> reactive, id<MTLTexture> transparency) {
  if (!reactive) return transparency;
  if (!transparency) return reactive;
  if (!device || !cb || !fence || !pipeline || reactive.width != transparency.width ||
      reactive.height != transparency.height) return nil;
  MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
      width:reactive.width height:reactive.height mipmapped:NO];
  desc.storageMode = MTLStorageModePrivate;
  desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
  id<MTLTexture> output = [device newTextureWithDescriptor:desc];
  if (!output) return nil;
  id<MTLComputeCommandEncoder> encoder = [cb computeCommandEncoder];
  if (!encoder) return nil;
  [encoder waitForFence:fence];
  [encoder setComputePipelineState:pipeline];
  [encoder setTexture:reactive atIndex:0];
  [encoder setTexture:transparency atIndex:1];
  [encoder setTexture:output atIndex:2];
  [encoder dispatchThreads:MTLSizeMake(output.width, output.height, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
  [encoder updateFence:fence];
  [encoder endEncoding];
  return output;
}

}  // namespace mcla::gpu
