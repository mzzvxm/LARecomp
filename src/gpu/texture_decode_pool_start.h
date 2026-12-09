#pragma once

#include <exception>

#include "texture_decode_pool.h"

namespace mcla::gpu {

template <typename CreateWorker>
void DecodePool::StartWorkers(uint32_t threads, CreateWorker&& create_worker) {
  if (running() || threads == 0) {
    return;
  }
  PrepareStart();
  try {
    // Once a thread exists, recording its ownership must succeed before starting another one.
    workers_.reserve(threads);
    for (uint32_t i = 0; i < threads; ++i) {
      workers_.push_back(create_worker(i, [this, i] { WorkerMain(i); }));
    }
  } catch (const std::exception&) {
    // Thread creation and vector storage are optional. Stop wakes and joins every worker
    // already created, so the cache sees the same empty pool as an explicit zero-worker start.
    Stop();
  }
}

}  // namespace mcla::gpu
