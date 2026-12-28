#pragma once
// ===========================================================================
// Which of the game's streaming requests are set aside while the streaming heap has no room for them (stream_queue.cpp). Pure: no guest, no SDK;
// stream_queue_test.cpp checks it.
// ===========================================================================
// rage::pgQueueScheduler starts one request at a time, always the one with the lowest priority number, and a request it finds no memory for goes back
// to the queue and is taken again at the next frame. The city is last in that order: a sector is queued at its distance + 2003, and only while no
// request under 1000 waits. So one car part or rim that never fits stops every sector from loading, and the city pages one sector out every few
// frames to make room for it. What is left is the coarse one-model-a-sector city, everywhere, for as long as that request waits.
//
// A request under 1000 therefore gets the game's own treatment for a while (kPatienceTries tries and kPatienceMs, in which the city makes room). If it
// still does not fit it is set aside: the scheduler passes over it and the city's check does not see it. It is tried again now and then without the
// city making room, which is enough when a car leaves and frees its parts, and with room made at kFullTryMs, less and less often.
// ===========================================================================

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <unordered_map>
#include <utility>

namespace mcla::hooks {

inline constexpr float kCityPriority = 1000.0f;  // sub_822D9DE0: a sector is queued only while no request under this waits

class StreamQueueRules {
 public:
  static constexpr uint32_t kPatienceTries = 60;
  static constexpr uint64_t kPatienceMs = 1000;
  // While other requests are set aside the heap is known to be full. The city pages a sector out at the third failed frame in a row, so two.
  static constexpr uint32_t kShortTries = 2;
  static constexpr uint64_t kProbeGapMs = 250;  // between two tries of requests set aside: a failed one costs the scheduler its frame
  static constexpr uint64_t kFullTryMs[] = {20'000, 40'000, 60'000};
  static constexpr uint64_t kForgetMs = 5'000;  // a request the queue has not shown for this long was taken out by the game

  enum class Failed { kKeepTrying, kSetAside, kStillAside };

  // The scheduler looks at this request: true = pass over it.
  bool PassOver(uint32_t request, uint64_t now) {
    if (waiting_.empty()) return false;
    const auto found = waiting_.find(request);
    if (found == waiting_.end()) return false;
    Waiting& w = found->second;
    w.seen = now;
    if (!w.aside) return false;
    if (now >= full_try_at_) {
      // One request at a time gets the city to make room again.
      full_try_at_ = now + kFullTryMs[std::min<size_t>(full_tries_++, std::size(kFullTryMs) - 1)];
      w.aside = false;
      w.full = true;
      w.tries = 0;
      w.since = now;
      --aside_;
      return false;
    }
    return now < w.probe_at || now < next_probe_;
  }

  // Whether the city's check for waiting requests should not count this one.
  bool Aside(uint32_t request) const {
    if (aside_ == 0) return false;
    const auto found = waiting_.find(request);
    return found != waiting_.end() && found->second.aside;
  }

  Failed OnNoMemory(uint32_t request, uint64_t now) {
    auto [found, fresh] = waiting_.try_emplace(request);
    Waiting& w = found->second;
    if (fresh) {
      w.first = w.since = now;
      w.full = aside_ == 0;
    }
    w.seen = now;
    ++w.tries;
    if (w.aside) {
      Rearm(w, now);
      return Failed::kStillAside;
    }
    const bool out_of_patience = w.full ? w.tries >= kPatienceTries && now - w.since >= kPatienceMs : w.tries >= kShortTries;
    if (!out_of_patience) return Failed::kKeepTrying;
    if (aside_ == 0 && full_tries_ == 0) full_try_at_ = now + kFullTryMs[full_tries_++];
    w.aside = true;
    ++aside_;
    Rearm(w, now);
    return Failed::kSetAside;
  }

  // The request got its memory. True when it had been set aside; `waited` is how long it took.
  bool OnStarted(uint32_t request, uint64_t now, uint64_t& waited) {
    if (waiting_.empty()) return false;
    const auto found = waiting_.find(request);
    if (found == waiting_.end()) return false;
    waited = now - found->second.first;
    const bool was_reported = found->second.reported;
    Erase(found);
    return was_reported;
  }

  // Drops the requests the game took out of its queue. Call it now and then.
  void Prune(uint64_t now) {
    for (auto it = waiting_.begin(); it != waiting_.end();) {
      it = now - it->second.seen > kForgetMs ? Erase(it) : std::next(it);
    }
  }

  // True once for each request: the caller writes its line.
  bool Report(uint32_t request) {
    const auto found = waiting_.find(request);
    return found != waiting_.end() && !std::exchange(found->second.reported, true);
  }

  size_t AsideCount() const { return aside_; }

 private:
  struct Waiting {
    uint64_t first = 0, since = 0, seen = 0, probe_at = 0;
    uint32_t tries = 0;
    bool full = true, aside = false, reported = false;
  };
  using Map = std::unordered_map<uint32_t, Waiting>;

  void Rearm(Waiting& w, uint64_t now) {
    // Every other request set aside gets its turn before this one does again.
    w.probe_at = now + kProbeGapMs * (aside_ + 1);
    next_probe_ = now + kProbeGapMs;
  }

  Map::iterator Erase(Map::iterator it) {
    if (it->second.aside) --aside_;
    it = waiting_.erase(it);
    if (waiting_.empty()) full_tries_ = 0;
    return it;
  }

  Map waiting_;
  size_t aside_ = 0, full_tries_ = 0;
  uint64_t full_try_at_ = 0, next_probe_ = 0;
};

}  // namespace mcla::hooks
