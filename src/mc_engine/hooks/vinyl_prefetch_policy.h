#pragma once

#include <chrono>
#include <cstdint>

namespace mc::vinyl_prefetch {

struct Decision {
    int32_t want = 0;
    bool keep_held = false;
    bool paused = false;
    bool gave_up = false;
};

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
