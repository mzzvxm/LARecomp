#include "metal_timestamp.h"

#include <plume_metal.h>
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
  auto queue = device ? device->createCommandQueue(RenderCommandListType::DIRECT) : nullptr;
  auto list = queue ? queue->createCommandList() : nullptr;
  constexpr uint32_t kOrderSamples = 256;
  auto pool = device ? device->createQueryPool(2, RenderQueryType::TIMESTAMP) : nullptr;
  auto fence = device ? device->createCommandFence() : nullptr;
  constexpr uint64_t kBytes = 16 * 1024 * 1024;
  auto src = device ? device->createBuffer(RenderBufferDesc::UploadBuffer(kBytes)) : nullptr;
  auto dst = device ? device->createBuffer(RenderBufferDesc::ReadbackBuffer(kBytes)) : nullptr;
  auto* native = device ? static_cast<MetalDevice*>(device.get())->mtl : nullptr;
  if (!native || !queue || !list || !pool || !fence || !src || !dst ||
      !static_cast<MetalQueryPool*>(pool.get())->sampleBuffer) return 2;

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
  pool->queryResults();
  const auto* samples = pool->getResults();
  if (bad_scale) end.cpu = begin.cpu + 2 * (end.cpu - begin.cpu);
  const auto elapsed = mcla::gpu::metal_timestamp::Duration(begin, end, samples[0], samples[1]);
  // The accepted interval must not overlap its double: otherwise the planted
  // scale error could pass whenever the timestamp bracket excludes some setup.
  const bool pass = completed && elapsed && command_ns > 0 &&
                    double(*elapsed) >= command_ns * 0.65 && double(*elapsed) <= command_ns * 1.25;
  std::printf("%s Plume counter %.3f ms; command buffer %.3f ms\n", pass ? "PASS" : "FAIL",
              elapsed ? double(*elapsed) / 1e6 : 0.0, command_ns / 1e6);
  return pass ? 0 : 1;
}
