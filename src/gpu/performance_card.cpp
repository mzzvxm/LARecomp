#include "performance_card.h"

#include <algorithm>
#include <chrono>
#include <mutex>

namespace mcla::performance {
namespace {

constexpr size_t kMaxEvents = 4096;
std::atomic<SessionId> g_active{0};
bool g_card_drawn = false;
// The lock covers only event transfer. The UI sorts and formats after draining.
std::mutex g_mutex;
SessionId g_next = 0;
std::vector<Event> g_pending;
bool g_overflow = false;

}  // namespace

int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}

SessionId Open() {
  std::lock_guard lock(g_mutex);
  g_pending.clear();
  g_overflow = false;
  g_active.store(++g_next, std::memory_order_release);
  return g_next;
}

void Close(SessionId session) {
  if (session != 0) {
    g_active.compare_exchange_strong(session, 0, std::memory_order_relaxed);
  }
}

SessionId ActiveSession() {
  return g_active.load(std::memory_order_acquire);
}

void BeginOverlayPass() {
  g_card_drawn = false;
}

void NoteCardDraw() {
  g_card_drawn = true;
}

void EndOverlayPass() {
  if (!g_card_drawn) {
    Close(ActiveSession());
  }
}

void Publish(SessionId session, Event event) {
  std::lock_guard lock(g_mutex);
  if (!session || ActiveSession() != session) {
    return;
  }
  if (g_pending.size() == kMaxEvents) {
    g_pending.clear();
    g_overflow = true;
  }
  g_pending.push_back(event);
}

bool Drain(SessionId session, std::vector<Event>& events) {
  events.clear();
  std::lock_guard lock(g_mutex);
  if (ActiveSession() != session) {
    return false;
  }
  g_pending.swap(events);
  const bool continuous = !g_overflow;
  g_overflow = false;
  return continuous;
}

void Intervals::Push(int64_t at) {
  if (at <= 0 || at == previous_) {
    return;
  }
  if (at < previous_) {
    Reset();
  }
  if (previous_ != 0) {
    samples_.push_back({at, at - previous_});
  }
  previous_ = at;
  while (!samples_.empty() && samples_.front().end <= at - kSlowWindow) {
    samples_.pop_front();
  }
}

void Intervals::Reset() {
  previous_ = 0;
  samples_.clear();
}

Rate Intervals::Mean(int64_t now) const {
  Rate rate;
  int64_t total = 0;
  for (const Sample& s : samples_) {
    if (s.end <= now - kRateWindow || s.end > now) {
      continue;
    }
    if (rate.count++ == 0) {
      rate.from = s.end - s.duration;
    }
    rate.to = s.end;
    total += s.duration;
  }
  if (rate.count != 0) {
    rate.fps = double(rate.count) * kSecond / double(total);
    rate.mean_ms = double(total) / double(rate.count) / 1e6;
  }
  return rate;
}

Slow Intervals::Tail(int64_t now) const {
  std::vector<int64_t> times;
  times.reserve(samples_.size());
  for (const Sample& s : samples_) {
    if (s.end > now - kSlowWindow && s.end <= now) {
      times.push_back(s.duration);
    }
  }
  if (times.empty()) {
    return {};
  }
  std::sort(times.begin(), times.end());
  const size_t n = times.size();
  const size_t slow_n = (n + 99) / 100;
  double slow_total = 0;
  for (size_t i = n - slow_n; i < n; ++i) {
    slow_total += double(times[i]);
  }
  return {double(slow_n) * kSecond / slow_total, double(times[n - n / 100 - 1]) / 1e6, n};
}

void Intervals::Graph(int64_t now, std::vector<float>& values) const {
  values.clear();
  if (previous_ <= now - kRateWindow) {
    return;
  }
  const size_t first = samples_.size() > kGraphSize ? samples_.size() - kGraphSize : 0;
  for (size_t i = first; i < samples_.size(); ++i) {
    const Sample& s = samples_[i];
    if (s.end > now - kSlowWindow && s.end <= now) {
      values.push_back(float(s.duration) / 1e6f);
    }
  }
}

void DlssRate::Push(DlssCount batch) {
  if (batch.from <= 0 || batch.to <= batch.from) {
    return;
  }
  if (!batches_.empty() && batch.from != batches_.back().to) {
    batches_.clear();
  }
  batches_.push_back(batch);
  while (!batches_.empty() && batches_.front().from < batch.to - kRateWindow) {
    batches_.pop_front();
  }
}

Rate DlssRate::Read(int64_t now) const {
  if (batches_.empty() || now - batches_.back().to >= kRateWindow) {
    return {};
  }
  Rate rate;
  rate.from = batches_.front().from;
  for (const DlssCount& batch : batches_) {
    if (batch.to > now) {
      break;
    }
    rate.count += batch.count;
    rate.to = batch.to;
  }
  if (rate.to <= rate.from) {
    return {};
  }
  rate.fps = double(rate.count) * kSecond / double(rate.to - rate.from);
  return rate;
}

}  // namespace mcla::performance
