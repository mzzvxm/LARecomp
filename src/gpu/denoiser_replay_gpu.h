#pragma once

#include "denoiser_history.h"
#include "denoiser_replay.h"
#include "denoiser_router.h"
#include "frame.h"

#include <deque>

namespace mcla::gpu {
class Device;
struct HostImage;

namespace denoiser_replay {

struct LiveFrame {
  uint64_t id;
  denoiser_capture::Rect render, grid;
  denoiser_capture::Camera camera;
  std::array<float, 3> sun_direction;
  float ambient, sun, exposure;
  uint32_t trace_divisor;
};

class Session {
 public:
  Session(Device& device, FrameRing& frames, std::shared_ptr<const ReplaySpec> spec, std::string_view api,
          std::optional<denoiser::Route> previous_route);
  ~Session();

  const std::shared_ptr<const ReplaySpec>& spec() const { return spec_; }
  bool feeds() const { return !spec_->source.empty(); }
  bool observing() const { return !failed_ && ordinal_ < count_; }
  bool skips_input() const { return observing() && recording_.source.skipped && recording_.rejection.empty(); }
  void ReportEndOfInput();
  Route route() const { return spec_->route; }
  bool Prepare(const LiveFrame& live);
  bool resets() const { return decision_.mode == denoiser_history::Mode::kRestart ||
                               decision_.mode == denoiser_history::Mode::kClearAndRestart; }
  bool needs_new_history() const { return replace_history_; }
  bool Upload(plume::RenderCommandList& list, const std::array<HostImage*, 4>& images);
  void Filtered(plume::RenderCommandList& list, const HostImage& result,
                const std::array<HostImage*, 4>& inputs, Route route, bool filter_recorded, bool history_read,
                const denoiser::Plan& plan, const denoiser::Outcome& outcome);
  void ResolveBegin(plume::RenderCommandList& list, plume::RenderTexture& texture, plume::RenderFormat format,
                    plume::RenderTextureLayout layout, uint32_t width, uint32_t height, uint32_t samples);
  void ResolveEnd(plume::RenderCommandList& list);
  void Present(uint64_t tag);
  bool EndTake();
  bool Fail(std::string_view why);

 private:
  struct Copy {
    std::string_view name;
    std::unique_ptr<plume::RenderBuffer> buffer;
    uint32_t row_bytes = 0, pitch = 0, width = 0, height = 0;
    plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  };
  struct Recorded {
    FrameWork work;
    SourceFrame source;
    std::vector<Copy> copies;
    std::array<std::string, 4> inputs;
    std::string reason, rejection;
    std::optional<uint64_t> previous_dispatch;
    bool filtered = false, resolved = false, raw = false, filter_recorded = false, history_read = false;
    denoiser::Plan route_plan;
    denoiser::Outcome route_outcome;
  };
  bool Readback(plume::RenderCommandList& list, std::string_view name, plume::RenderTexture& texture,
                plume::RenderFormat format, plume::RenderTextureLayout layout, denoiser_capture::Rect rect);
  void Poll();
  bool Write(Recorded& frame, size_t ordinal);
  void RetireCopies(Recorded& frame);

  Device& device_;
  FrameRing& frames_;
  std::shared_ptr<const ReplaySpec> spec_;
  TakeReader reader_;
  denoiser_history::Stream history_{{1, 0}};
  denoiser_history::Decision decision_;
  FrameWork history_work_;
  bool replace_history_ = false, failed_ = false, done_ = false, end_reported_ = false;
  size_t count_ = 0, ordinal_ = 0, written_ = 0;
  std::ofstream index_;
  std::string api_, take_id_, seed_id_;
  Recorded recording_;
  std::deque<Recorded> pending_;
  std::optional<denoiser::Route> last_route_;
  plume::RenderTexture* resolve_texture_ = nullptr;
  plume::RenderFormat resolve_format_ = plume::RenderFormat::UNKNOWN;
  plume::RenderTextureLayout resolve_layout_ = plume::RenderTextureLayout::UNKNOWN;
  denoiser_capture::Rect resolve_rect_;
};

}  // namespace denoiser_replay
}  // namespace mcla::gpu
