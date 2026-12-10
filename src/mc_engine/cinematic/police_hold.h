#pragma once

#include <atomic>

namespace mc::cinematic {

// The scene owns this request only while its police track is off.
class PoliceHold {
public:
    void Set(int police) { off_.store(police == 0, std::memory_order_release); }
    bool SuppressSpawn() const { return off_.load(std::memory_order_acquire); }
    bool SuppressActivation(bool enable) const { return enable && SuppressSpawn(); }

private:
    std::atomic<bool> off_{false};
};

}  // namespace mc::cinematic
