#pragma once

#include <memory>
#include <utility>

namespace mcla::gpu::mirror_overlay {

// Keep a take's resources together until the frame ring has run its pending
// query readbacks and the GPU can no longer reference any of them.
template <class Resources>
class CaptureResources {
 public:
  explicit operator bool() const { return bool(resources_); }

  Resources& Get() {
    if (!resources_) resources_ = std::make_unique<Resources>();
    return *resources_;
  }

  void Retire(auto& frames) { frames.Retire(std::move(resources_)); }
  void Shutdown() { resources_.reset(); }  // The caller has drained the ring.

 private:
  std::unique_ptr<Resources> resources_;
};

}  // namespace mcla::gpu::mirror_overlay
