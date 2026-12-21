#pragma once

#include <chrono>
#include <cstdint>
#include <vector>

namespace mc::vinyl_prefetch {

// Decides how many shapes the vinyl shape prefetch may hold this frame.
// A real stall (no layer progress for 3 s) gives up for the rest of the regen.
// A streamer allocation failure pauses taking new shapes once the flag has
// been seen clear since the regen began: the shapes already held stay held,
// and the next clean frame resumes. A flag set at the first sync of a regen
// is stale until seen clear. Run owns the progress clock; SyncPrefetch feeds
// it the guest state and applies the decision.
struct Decision {
    int32_t want = 0;
    bool keep_held = false;
    bool paused = false;
    bool gave_up = false;
};

struct ReachPlan {
    std::vector<uint16_t> held;
    std::vector<uint16_t> dropped;
    std::vector<uint16_t> taken;
};

// Decides which held shapes to drop and which desired shapes to take, without
// touching guest memory. keep_held leaves held alone and drops/takes nothing.
ReachPlan PlanReach(const std::vector<uint16_t>& held, const std::vector<uint16_t>& desired,
                    bool keep_held);

class Gate {
  public:
    void Reset();
    bool GaveUp() const { return gave_up; }
    bool PausedByAlloc() const { return paused && !gave_up; }
    int32_t Want(bool stalled, bool alloc_failed, int32_t budget);

  private:
    bool gave_up = false;
    bool armed = false;
    bool paused = false;
};

class Run {
  public:
    void Reset();
    Decision Step(uint32_t layer_key, std::chrono::steady_clock::time_point now, bool has_held,
                  bool alloc_failed, int32_t budget);

  private:
    Gate gate;
    uint32_t progress_key = ~0u;
    std::chrono::steady_clock::time_point progress_at{};
};

}  // namespace mc::vinyl_prefetch
