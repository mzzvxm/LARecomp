#pragma once

#include <plume_metal.h>

namespace mcla::gpu {

// Hand untracked Plume resources to external Metal work on the same command
// buffer. The external work must wait on and update `fence`. The caller keeps
// the fence and every resource alive until the command buffer completes.
inline bool BeginMetalExternalWork(plume::MetalCommandList* list, MTL::Fence* fence) {
  if (!list || !list->mtl || !fence) return false;
  constexpr uint64_t all = (uint64_t{1} << plume::MetalBarrierStage::COUNT) - 1;
  constexpr uint64_t copy = uint64_t{1} << plume::MetalBarrierStage::COPY;
  list->endOtherEncoders(plume::EncoderType::None);
  list->handlePendingClears();
  list->setBarrier(all, copy);
  list->checkActiveBlitEncoder();
  list->activeBlitEncoder->updateFence(fence);
  list->endActiveBlitEncoder();
  list->activeType = plume::EncoderType::None;
  return true;
}

inline void EndMetalExternalWork(plume::MetalCommandList* list, MTL::Fence* fence) {
  constexpr uint64_t all = (uint64_t{1} << plume::MetalBarrierStage::COUNT) - 1;
  constexpr uint64_t copy = uint64_t{1} << plume::MetalBarrierStage::COPY;
  list->checkActiveBlitEncoder();
  list->activeBlitEncoder->waitForFence(fence);
  list->endActiveBlitEncoder();
  list->activeType = plume::EncoderType::None;
  list->setBarrier(copy, all);
}

}  // namespace mcla::gpu
