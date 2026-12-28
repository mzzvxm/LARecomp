#pragma once

#include <algorithm>
#include <array>
#include <deque>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace mcla::hooks {

inline constexpr float kCityPriority = 1000.0f;

// Classify the request by its submitter and original priority.
inline bool CanYield(uint32_t caller, float priority) {
  if (!(priority < kCityPriority)) return false;
  switch (caller) {
    case 0x82373290:
    case 0x8237547C: case 0x823754A8:
    case 0x82375610: case 0x8237563C:
      return true;
    default: return false;
  }
}

// Compare the actual stream objects. A shared request for the local car
// must keep its original priority even if another car submitted it first.
struct PlayerStreams {
  std::array<uint32_t, 55 * 3 + 4 + 6> objects{};
  size_t count = 0;

  uint32_t car = 0, wheels = 0, table = 0;
  std::array<uint32_t, 2> fallback{};
  uint32_t secondary = 0;

  bool operator==(const PlayerStreams&) const = default;

  template <class Word, class Byte>
  bool Sample(Word word, Byte byte) {
    PlayerStreams first, second;
    const bool stable = first.Read(word, byte) && second.Read(word, byte) && first == second;
    *this = stable ? first : PlayerStreams{};
    return stable;
  }

  template <class Word, class Byte>
  bool Read(Word word, Byte byte) {
    count = 0;
    auto valid = [](uint32_t p, uint32_t extent) { return p >= 0x10000 && p <= 0xE0000000u - extent; };
    car = word(0x8288DCF8);
    if (!valid(car, 5972)) return false;
    const auto owner = word(car + 20);
    if (!valid(owner, 136)) return false;
    const auto data = word(owner + 80), config = word(owner + 132);
    if (!valid(data, 42) || !valid(config, 2199)) return false;
    table = word(data + 32);
    if (!valid(table, 6628)) return false;
    for (unsigned offset : {6600u, 6604u, 6608u, 6612u, 6616u, 6624u}) objects[count++] = word(table + offset);
    const unsigned slots = byte(data + 41) ? 55 : 44;
    for (unsigned slot = 0; slot < slots; ++slot) {
      const unsigned variant = byte(config + 2144 + slot);
      if (variant >= 10) return false;
      const auto part = table + 12 * (10 * slot + variant);
      for (unsigned lod = 0; lod < 3; ++lod) objects[count++] = word(part + 4 * lod);
    }
    wheels = word(0x8288E010);
    if (!valid(wheels, 52)) return false;
    for (unsigned i = 0; i < 2; ++i) {
      const auto index = word(car + 5964 + 4 * i);
      const auto entries = word(wheels + 4 * i);
      const bool changing = i == 1 && index == UINT32_MAX;
      if (!changing && index >= entries) return false;
      for (unsigned offset : {28u, 32u}) {
        const auto array = word(wheels + offset + 16 * i);
        if (!valid(array, 1) || entries > (0xE0000000u - array) / 16) return false;
        if (changing) {
          secondary = entries;
          fallback[(offset - 28) / 4] = array;
        } else {
          objects[count++] = array + 16 * index;
        }
      }
    }
    return true;
  }

  bool Contains(uint32_t request) const {
    for (auto start : fallback) {
      if (request >= start && (request - start) % 16 == 0 && (request - start) / 16 < secondary) return true;
    }
    return std::find(objects.begin(), objects.begin() + count, request) != objects.begin() + count;
  }
};

class StreamDemand {
 public:
  void Submit(uint32_t request, uint32_t caller, float raw) {
    if (!CanYield(caller, raw)) {
      optional_.erase(request);
      if (raw < kCityPriority) required_.insert(request);
      else required_.erase(request);
    } else if (!required_.contains(request)) {
      optional_.insert(request);
    }
  }

  void Remove(uint32_t request) {
    optional_.erase(request);
    required_.erase(request);
  }

  bool PriorityWaiting(const PlayerStreams& player) const {
    return !required_.empty() || std::any_of(optional_.begin(), optional_.end(), [&](auto id) { return player.Contains(id); });
  }
  size_t OptionalCount() const { return optional_.size(); }
  bool Optional(uint32_t request) const { return optional_.contains(request); }

 private:
  std::unordered_set<uint32_t> optional_, required_;
};

// A failed allocation has to survive an actual city pass with neither
// eviction candidate, then fail again. A scan alone never spends a retry.
class StreamQueueRules {
 public:
  enum class Failed { kKeepTrying, kSetAside, kStillAside, kTurn };

  // Attribute each pressure sample to a single request.
  void Published(uint32_t request, bool already_set) {
    published_ = already_set && published_ != request ? 0 : request;
  }

  void CityPass(bool pressure, uint32_t used, uint32_t sectors, uint64_t now) {
    Observe(now, used);
    residents_ = pressure && (residents_ || sectors != 0);
    city_until_ = now + 500;
    if (!sectors && !residents_) active_ = 0;
    const auto owner = pressure ? published_ : 0;
    // Give an empty scene a full second to start. Only consecutive
    // city passes under pressure from the same read count.
    if (!owner || owner != sampled_ || sectors) empty_since_ = now;
    sampled_ = owner;
    sustained_ = owner && now - empty_since_ >= 1000;
    published_ = exhausted_ = 0;
    if (sectors < sectors_) ++release_;
    sectors_ = sectors;
    used_ = used;
  }

  void NoCandidate() {
    if (residents_ || sustained_) exhausted_ = sampled_;
  }

  bool PassOver(uint32_t request, uint64_t now, bool fresh = false, bool priority_waiting = false) const {
    if (priority_waiting || fresh) return waiting_.contains(request);
    if (now >= city_until_) {
      const auto it = waiting_.find(request);
      return it != waiting_.end() && (request != order_.front() ||
             (quiet_release_ == release_ && now < quiet_until_));
    }
    if (Due(now)) return waiting_.contains(request) && request != order_.front();
    const auto it = waiting_.find(request);
    if (it == waiting_.end()) return false;
    const auto& w = it->second;
    return w.release == release_ || now < quiet_until_;
  }

  void Observe(uint64_t now, uint32_t used) {
    if (used < used_) ++release_;
    used_ = used;
    if (now >= city_until_) {
      residents_ = false;
      active_ = sampled_ = exhausted_ = 0;
    }
  }

  bool Due(uint64_t now) const { return (sectors_ || residents_) && now < city_until_ && !order_.empty() && now >= next_; }
  bool Aside(uint32_t request) const { return request != active_ && waiting_.contains(request); }

  Failed OnNoMemory(uint32_t request, uint64_t now) {
    if (now >= city_until_ && waiting_.contains(request)) {
      Rotate(request);
      Rearm(waiting_.at(request), now);
      return Failed::kStillAside;
    }
    if (Due(now) && request == order_.front() && !active_) {
      active_ = request;
      return Failed::kTurn;
    }
    if (Aside(request)) {
      Rearm(waiting_.at(request), now);
      return Failed::kStillAside;
    }
    if (request != exhausted_) return Failed::kKeepTrying;
    auto [it, fresh] = waiting_.try_emplace(request);
    if (fresh) {
      if (order_.empty()) next_ = now + kSpacing;
      it->second.first = now;
    } else {
      order_.pop_front();
      active_ = 0;
      next_ = now + kSpacing;
    }
    order_.push_back(request);
    exhausted_ = 0;
    it->second.release = release_;
    return Failed::kSetAside;
  }

  void OnReadFailure(uint32_t request, uint64_t now) {
    const auto it = waiting_.find(request);
    if (it != waiting_.end()) {
      if (now >= city_until_) Rotate(request);
      Rearm(it->second, now);
    }
  }

  bool OnStarted(uint32_t request, uint64_t now, uint64_t& waited) {
    const auto it = waiting_.find(request);
    if (it != waiting_.end()) {
      if (Aside(request) && !Due(now)) Rearm(it->second, now);
      waited = now - it->second.first;
      if (Due(now) && request == order_.front()) next_ = now + kSpacing;
    }
    return Forget(request);
  }

  void Protect(const PlayerStreams& player) {
    for (auto it = waiting_.begin(); it != waiting_.end();) {
      const auto request = (it++)->first;
      if (player.Contains(request)) Forget(request);
    }
  }

  bool Forget(uint32_t request) {
    if (request == published_) published_ = 0;
    if (request == sampled_) sampled_ = 0;
    if (request == exhausted_) exhausted_ = 0;
    if (!waiting_.erase(request)) return false;
    if (request == active_) active_ = 0;
    std::erase(order_, request);
    return true;
  }

  bool Enabled(bool setting) {
    if (!setting) Reset();
    return setting;
  }

  void Reset() {
    residents_ = false;
    quiet_until_ = city_until_ = 0;
    waiting_.clear();
    order_.clear();
    active_ = 0;
    published_ = sampled_ = exhausted_ = 0;
  }

  bool Tracked(uint32_t request) const { return waiting_.contains(request); }
  size_t WaitingCount() const { return waiting_.size(); }
  size_t AsideCount() const { return waiting_.size() - (active_ != 0); }

 private:
  void Rotate(uint32_t request) {
    active_ = 0;
    if (request == order_.front()) {
      order_.pop_front();
      order_.push_back(request);
    }
  }

  bool residents_ = false, sustained_ = false;
  uint64_t empty_since_ = 0;
  uint64_t city_until_ = 0, quiet_until_ = 0, quiet_release_ = 0;
  struct Waiting {
    uint64_t first = 0, release = 0;
  };

  void Rearm(Waiting& w, uint64_t now) {
    quiet_until_ = now + 250;
    quiet_release_ = release_;
    w.release = release_;
  }

  // Only an allocation starts a pressure turn. The minute is recovery
  // time between turns, never a limit on how long a file can page out.
  static constexpr uint64_t kSpacing = 60'000;
  std::deque<uint32_t> order_;
  uint32_t active_ = 0;
  uint64_t next_ = 0;
  std::unordered_map<uint32_t, Waiting> waiting_;
  uint32_t published_ = 0, sampled_ = 0, exhausted_ = 0;
  uint32_t used_ = 0, sectors_ = 0;
  uint64_t release_ = 0;
};

// +6212 is a shared byte. The city samples it before taking the queue lock.
inline void PublishPressure(uint8_t& latch, bool probe) {
  if (!probe) std::atomic_ref<uint8_t>(latch).store(1);
}

inline uint8_t TakePressure(uint8_t& latch) {
  return std::atomic_ref<uint8_t>(latch).exchange(0);
}

struct StreamAttempt {
  uint32_t scheduler = 0, request = 0;
  bool allocation_failed = false;

  void Allocated(uint32_t owner, uint32_t table, bool ok) {
    if (request && owner == request && table >= scheduler + 44 &&
        table - scheduler - 44 < 4 * 1540 && (table - scheduler - 44) % 1540 == 0) {
      allocation_failed = !ok;
    }
  }
};

}  // namespace mcla::hooks
