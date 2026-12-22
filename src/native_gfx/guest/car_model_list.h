#pragma once

#include <cstdint>
#include <mutex>

namespace mcla::native_gfx {

// The racer render client owns the list of mcCarGfxType objects. An empty
// model is still visited until its destructor removes it from that list.
class CarModelList {
 public:
  using Guard = std::unique_lock<std::recursive_mutex>;

  [[nodiscard]] Guard ForClient(const uint8_t* client) {
    // Final vtable installed by sub_82360FA0. Other render clients share
    // the generic list routines and have independent lifetimes.
    if (client[0] != 0x82 || client[1] != 0x04 ||
        client[2] != 0x7F || client[3] != 0x4C) return {};
    return Guard(mutex_);
  }

  [[nodiscard]] Guard ForDestruction() { return Guard(mutex_); }

 private:
  std::recursive_mutex mutex_;
};

}  // namespace mcla::native_gfx
