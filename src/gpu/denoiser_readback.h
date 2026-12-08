#pragma once

#include <chrono>
#include <deque>
#include <memory>

#include "denoiser_take.h"
#include "frame.h"

namespace mcla::gpu {
class Device;
struct HostImage;
}

namespace mcla::gpu::denoiser_capture {

class BounceGuidePass;

// Render-thread producer. The frame ring owns the completion markers. The
// writer only sees CPU memory and never waits for the render thread to flush it.
class Readback {
 public:
  Readback(Device& device, FrameRing& frames);
  ~Readback();
  bool Active(const std::shared_ptr<const TakeSpec>& spec);
  void RecordBounce(plume::RenderCommandList& list, Frame frame, Effect effect,
                    const std::array<const HostImage*, 5>& images, GuideView view);
  void Present(uint64_t tag, const std::shared_ptr<const TakeSpec>& active);
  bool Idle() const;
  void Shutdown();

 private:
  struct Worker;
  struct Copy {
    std::unique_ptr<plume::RenderBuffer> buffer;
    size_t bytes = 0;
  };
  struct Pending {
    Frame frame;
    FrameWork work;
    std::vector<Copy> copies;
    size_t bytes = 0;
  };

  void Poll();
  bool WaitForRoom(size_t bytes);
  void Record(plume::RenderCommandList& list, Frame frame, Effect effect,
              std::span<const HostImage* const> images);
  void Recycle(Pending& pending);
  void Fail(const char* why);

  Device& device_;
  FrameRing& frames_;
  std::shared_ptr<const TakeSpec> spec_;
  std::shared_ptr<const TakeSpec> rejected_spec_;
  std::unique_ptr<Worker> worker_;
  Pending recording_;
  std::deque<Pending> pending_;
  std::vector<Copy> free_;
  std::optional<Camera> last_camera_;
  std::optional<GuideView> last_guide_view_;
  std::unique_ptr<BounceGuidePass> guide_pass_;
  size_t reserved_bytes_ = 0;
  uint32_t wait_count_ = 0;
  std::chrono::steady_clock::duration wait_elapsed_{};
  uint32_t presented_ = 0;
  bool failed_ = false;
};

}  // namespace mcla::gpu::denoiser_capture
