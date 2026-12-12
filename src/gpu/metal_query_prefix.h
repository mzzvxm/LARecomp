#pragma once

#include <plume_metal.h>

#include <cstring>

namespace mcla::gpu::metal_query {

// Only resolve samples written by this frame; unused slots need not be sampled.
inline bool ReadPrefix(plume::MetalQueryPool* pool, uint32_t count) {
  if (!pool || !pool->sampleBuffer || count == 0 || count > pool->results.size()) return false;
  auto* autorelease = NS::AutoreleasePool::alloc()->init();
  const NS::Data* data = pool->sampleBuffer->resolveCounterRange(NS::Range(0, count));
  const size_t bytes = size_t(count) * sizeof(uint64_t);
  const bool valid = data && data->length() >= bytes && data->mutableBytes();
  if (valid) std::memcpy(pool->results.data(), data->mutableBytes(), bytes);
  autorelease->drain();
  return valid;
}

}  // namespace mcla::gpu::metal_query
