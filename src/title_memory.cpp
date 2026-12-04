#include "title_memory.h"

#include <algorithm>
#include <chrono>
#include <string_view>

#include <rex/kernel/heap.h>
#include <rex/kernel/title_runtime.h>

#include "larecomp_log.h"
#include "mc_engine/online/server_browser/browser_join.h"

namespace larecomp::title_memory {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kSampleInterval = std::chrono::milliseconds(250);

// The app's UI thread owns the sampler for the lifetime of the loaded title.
Clock::time_point next_sample;
Clock::time_point next_trace;
GrowthLog growth;
uint32_t peak_pages = 0;

Sample Read(rex::kernel::TitleRuntime& title) {
  // This is the implementation returned by the SDK's title runtime. Both reads are lock-free counters.
  const auto& heap = static_cast<const rex::kernel::GuestAddressSpace&>(title.GetGuestHeap());
  const uint32_t pages = heap.GetTitlePages();
  peak_pages = std::max(peak_pages, pages);
  Sample sample{pages, heap.GetBudgetPages(), peak_pages, true};
  latest.Store(sample);
  return sample;
}

void Log(const Sample& sample, rex::log::Level level) {
  char buffer[192];
  crash::Text text(buffer, sizeof(buffer));
  AppendSample(text, sample);
  REXLOG_DETAIL_WRITE(log::App, level, "{}", std::string_view(text.data(), text.size()));
}

}  // namespace

void Start(rex::kernel::TitleRuntime& title) {
  growth = {};
  peak_pages = 0;
  Read(title);
  next_sample = Clock::now();
  next_trace = next_sample;
}

void Tick(rex::kernel::TitleRuntime& title) {
  const auto now = Clock::now();
  if (now < next_sample) return;
  next_sample = now + kSampleInterval;
  const auto sample = Read(title);
  const bool due = growth.Due(sample.used_pages, browser::WorldReady());
  if (due) Log(sample, rex::log::Level::kInfo);

  // Existing category trace logging can show steady or falling usage too.
  if (now >= next_trace) {
    next_trace = now + std::chrono::seconds(1);
    if (!due && log::App.IsEnabled(rex::log::Level::kTrace)) Log(sample, rex::log::Level::kTrace);
  }
}

}  // namespace larecomp::title_memory
