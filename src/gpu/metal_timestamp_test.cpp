#include "metal_timestamp.h"
#include "metal_query_prefix.h"

#include <plume_metal.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }

int main(int argc, char** argv) {
  using namespace plume;
  using mcla::gpu::metal_timestamp::Sample;
  const bool bad_scale = argc > 1 && std::strcmp(argv[1], "--bad-scale") == 0;
  const bool order = argc > 1 && std::strcmp(argv[1], "--order") == 0;
  auto api = CreateMetalInterface();
  auto device = api ? api->createDevice("") : nullptr;
  auto* metal = static_cast<MetalDevice*>(device.get());
  auto* native = metal ? metal->mtl : nullptr;
  if (!native) { std::puts("No Metal device"); return 2; }
  if (!metal->findTimestampCounterSet()) {
    std::puts("SKIPPED: the Metal device has no timestamp counter set");
    return 0;
  }
  if (!native->supportsCounterSampling(MTL::CounterSamplingPointAtBlitBoundary) &&
      !native->supportsCounterSampling(MTL::CounterSamplingPointAtStageBoundary)) {
    std::puts("SKIPPED: the Metal device cannot sample timestamps around blits");
    return 0;
  }
  auto queue = device->createCommandQueue(RenderCommandListType::DIRECT);
  auto list = queue ? queue->createCommandList() : nullptr;
  constexpr uint32_t kOrderSamples = 256;
  auto pool = device->createQueryPool(kOrderSamples, RenderQueryType::TIMESTAMP);
  auto fence = device->createCommandFence();
  constexpr uint64_t kBytes = 16 * 1024 * 1024;
  auto src = device->createBuffer(RenderBufferDesc::UploadBuffer(kBytes));
  auto dst = device->createBuffer(RenderBufferDesc::ReadbackBuffer(kBytes));
  if (!queue || !list || !pool || !fence || !src || !dst ||
      !static_cast<MetalQueryPool*>(pool.get())->sampleBuffer) {
    std::puts("Failed to allocate Metal timestamp test resources");
    return 2;
  }

  if (!bad_scale) {
    auto order_pool = device->createQueryPool(kOrderSamples, RenderQueryType::TIMESTAMP);
    if (!order_pool || !static_cast<MetalQueryPool*>(order_pool.get())->sampleBuffer) return 2;
    unsigned backwards[2] = {};
    for (int repeat = 0; repeat < 16; ++repeat) {
      list->begin();
      list->resetQueryPool(order_pool.get(), 0, kOrderSamples);
      for (uint32_t i = 0; i < kOrderSamples; ++i) {
        if ((repeat & 1) && (i & 1)) list->copyBufferRegion(dst->at(0), src->at(0), 4096);
        list->writeTimestamp(order_pool.get(), i);
      }
      list->end();
      queue->executeCommandLists(list.get(), fence.get());
      queue->waitForCommandFence(fence.get());
      order_pool->queryResults();
      const auto* values = order_pool->getResults();
      for (uint32_t i = 1; i < kOrderSamples; ++i) backwards[repeat & 1] += values[i] < values[i - 1];
    }
    const bool pass = !backwards[0] && !backwards[1];
    std::printf("%s out-of-order Metal timestamp pairs: empty %u, interleaved %u\n",
                pass ? "PASS" : "FAIL", backwards[0], backwards[1]);
    if (!pass) return 1;
    if (order) return 0;
  }

  Sample begin, end;
  native->sampleTimestamps(&begin.cpu, &begin.gpu);
  list->begin();
  auto* command = static_cast<MetalCommandList*>(list.get())->mtl;
  command->retain();
  list->resetQueryPool(pool.get(), 0, 2);
  list->writeTimestamp(pool.get(), 0);
  for (int i = 0; i < 16; ++i) list->copyBufferRegion(dst->at(0), src->at(0), kBytes);
  list->writeTimestamp(pool.get(), 1);
  list->end();
  queue->executeCommandLists(list.get(), fence.get());
  queue->waitForCommandFence(fence.get());
  native->sampleTimestamps(&end.cpu, &end.gpu);
  const double command_ns = (command->GPUEndTime() - command->GPUStartTime()) * 1e9;
  const bool completed = command->status() == MTL::CommandBufferStatusCompleted;
  command->release();
  auto* metal_pool = static_cast<MetalQueryPool*>(pool.get());
  const bool prefix = mcla::gpu::metal_query::ReadPrefix(metal_pool, 2) &&
                      !mcla::gpu::metal_query::ReadPrefix(metal_pool, 0) &&
                      !mcla::gpu::metal_query::ReadPrefix(metal_pool, kOrderSamples + 1) &&
                      !mcla::gpu::metal_query::ReadPrefix(nullptr, 2);
  std::printf("%s Metal timestamp prefix with unwritten suffix and invalid counts\n", prefix ? "PASS" : "FAIL");
  if (!prefix) return 1;
  const auto* samples = pool->getResults();
  if (bad_scale) end.cpu = begin.cpu + 2 * (end.cpu - begin.cpu);
  const auto elapsed = mcla::gpu::metal_timestamp::Duration(begin, end, samples[0], samples[1]);
  // The accepted interval must not overlap its double: otherwise the planted
  // scale error could pass whenever the timestamp bracket excludes some setup.
  const bool pass = completed && elapsed && command_ns > 0 &&
                    double(*elapsed) >= command_ns * 0.65 && double(*elapsed) <= command_ns * 1.25;
  std::printf("%s Plume counter %.3f ms; command buffer %.3f ms\n", pass ? "PASS" : "FAIL",
              elapsed ? double(*elapsed) / 1e6 : 0.0, command_ns / 1e6);
  if (pass && !bad_scale) {
    constexpr uint32_t kSamples = 33;
    auto segments = device->createQueryPool(kSamples, RenderQueryType::TIMESTAMP);
    if (!segments) return 2;
    constexpr unsigned kRepeats = 16;
    unsigned too_short = 0, invalid = 0, failed_runs = 0;
    double min_ms = 1e9, max_ms = 0;
    // A timestamp must precede the following copy, not merely follow the
    // previous timestamp. Allow 80% margin against the measured copy cost.
    const double threshold = (command_ns / 16) * 0.2;
    for (unsigned repeat = 0; repeat < kRepeats; ++repeat) {
      Sample s, e;
      native->sampleTimestamps(&s.cpu, &s.gpu);
      list->begin();
      list->resetQueryPool(segments.get(), 0, kSamples);
      for (uint32_t i = 0; i < kSamples; ++i) {
        list->writeTimestamp(segments.get(), i);
        if (i + 1 < kSamples) list->copyBufferRegion(dst->at(0), src->at(0), kBytes);
      }
      list->end();
      queue->executeCommandLists(list.get(), fence.get());
      queue->waitForCommandFence(fence.get());
      native->sampleTimestamps(&e.cpu, &e.gpu);
      segments->queryResults();
      const auto* v = segments->getResults();
      bool failed = false;
      for (uint32_t i = 0; i + 1 < kSamples; ++i) {
        const auto d = mcla::gpu::metal_timestamp::Duration(s, e, v[i], v[i + 1]);
        if (!d) { ++invalid; failed = true; continue; }
        min_ms = std::min(min_ms, double(*d) / 1e6);
        max_ms = std::max(max_ms, double(*d) / 1e6);
        if (double(*d) < threshold) { ++too_short; failed = true; }
      }
      failed_runs += failed;
    }
    std::printf("%s interleaved 16 MiB copy intervals: %u/%u runs failed, short %u invalid %u, range %.3f-%.3f ms, floor %.3f ms\n",
                !too_short && !invalid ? "PASS" : "FAIL", failed_runs, kRepeats, too_short, invalid, min_ms, max_ms, threshold / 1e6);
    if (too_short || invalid) return 1;
  }
  return pass ? 0 : 1;
}
