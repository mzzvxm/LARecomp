#pragma once

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

namespace mcla::gpu {

// Plume creates command buffers with unretained references. Keep external
// work's scaler, fence and textures alive until its submission has completed.
inline void KeepMetalResourcesUntilCompleted(id<MTLCommandBuffer> commands, NSArray* resources) {
  NSArray* retained = [resources copy];
  [commands addCompletedHandler:^(id<MTLCommandBuffer>) { (void)retained.count; }];
}

}  // namespace mcla::gpu
