#pragma once

#include <atomic>
#include <cstdint>

#include "crash_report_util.h"

namespace rex::kernel {
class TitleRuntime;
}

namespace larecomp::title_memory {

struct Sample {
  uint32_t used_pages = 0;
  uint32_t budget_pages = 0;
  uint32_t peak_pages = 0;
  bool taken = false;
};

class GrowthLog {
 public:
  bool Due(uint32_t pages, bool world_ready) {
    if (!started_ && !world_ready) return false;
    if (started_ && (pages < last_pages_ || pages - last_pages_ < kGrowthPages)) return false;
    started_ = true;
    last_pages_ = pages;
    return true;
  }

 private:
  // 2 MiB can show growth within a few MiB of headroom without logging small allocations.
  static constexpr uint32_t kGrowthPages = 2 * 256;
  uint32_t last_pages_ = 0;
  bool started_ = false;
};

inline void AppendMiB(crash::Text& text, uint32_t pages) {
  constexpr uint64_t kPagesPerMiB = 256;
  const auto tenths = (uint64_t{pages} * 10 + kPagesPerMiB / 2) / kPagesPerMiB;
  text.Dec(tenths / 10);
  text.Char('.');
  text.Dec(tenths % 10);
}

inline void AppendSample(crash::Text& text, const Sample& sample) {
  text.Str("Title memory (sampled): ");
  if (!sample.taken) {
    text.Str("unavailable");
    return;
  }
  AppendMiB(text, sample.used_pages);
  text.Str(" MiB used / ");
  if (sample.budget_pages) {
    AppendMiB(text, sample.budget_pages);
    text.Str(" MiB cap");
  } else {
    text.Str("uncapped");
  }
  text.Str(", peak ");
  AppendMiB(text, sample.peak_pages);
  text.Str(" MiB");
}

// The report can run on an interrupted thread. The used and peak values are
// published in one word, so the reader needs no locks or retries. The budget
// is fixed for the running title. Nothing is marked taken before the first
// sample.
class PublishedSample {
 public:
  void Store(const Sample& sample) {
    budget_.store(sample.budget_pages, std::memory_order_relaxed);
    title_.store(Pack(sample.peak_pages, sample.used_pages), std::memory_order_relaxed);
    taken_.store(sample.taken, std::memory_order_release);
  }

  Sample Load() const {
    const bool taken = taken_.load(std::memory_order_acquire);
    const uint64_t title = title_.load(std::memory_order_relaxed);
    return {uint32_t(title), budget_.load(std::memory_order_relaxed), uint32_t(title >> 32), taken};
  }

 private:
  static uint64_t Pack(uint32_t high, uint32_t low) { return (uint64_t{high} << 32) | low; }
  static_assert(std::atomic<uint64_t>::is_always_lock_free &&
                std::atomic<uint32_t>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);
  std::atomic<uint64_t> title_{0};
  std::atomic<uint32_t> budget_{0};
  std::atomic<bool> taken_{false};
};

inline constinit PublishedSample latest;

void Start(rex::kernel::TitleRuntime& title);
void Tick(rex::kernel::TitleRuntime& title);

}  // namespace larecomp::title_memory
