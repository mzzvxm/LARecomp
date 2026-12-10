#pragma once

// Denoiser input take, schema 1. A new take directory contains frames.jsonl
// (one UTF-8 JSON object and LF per rendered update) and chunks/NNNNNNNN.bin
// (eight-digit ordinals from zero). Files are local. The manifest records the
// build and scene hashes, device, fixed step, plane declarations and sizes
// and SHA-256 digests for the clear bytes of every chunk and the frame index.
// The manifest is published last. An interrupted directory without it is
// incomplete. Coordinates are upper-left origin, pixels, with exclusive
// right/bottom bounds. Frames describe the render rect, pose and effects.
// Each effect declares its grid and its native planes. Spans map consecutive
// rows to offsets within uncompressed chunks of at most 16 MiB. Chunks are
// filled in frame/effect/plane/row order, without row padding or split rows.
// Channel scalars are little-endian and interleaved. A plane's crop is
// relative to its stored image, all of which is written.

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mcla::gpu::denoiser_capture {

inline constexpr uint32_t kChunkBytes = 16u << 20;

constexpr std::array<float, 2> GuideJitter(std::array<float, 2> raster, uint32_t stride) {
  return stride ? std::array{-raster[0] / float(stride), -raster[1] / float(stride)} : std::array{0.0f, 0.0f};
}

struct PlaneType {
  std::string_view id;
  std::string_view scalar_format;
  uint32_t pixel_bytes;
  std::span<const std::string_view> channels, units, spaces;
  std::string_view convention, validity;
};

struct TakeSpec {
  std::filesystem::path directory;
  std::string scene_sha256, scene_name, game_commit, gi_setting;
  uint64_t first_update = 0;
  uint64_t step_ticks = 0, ticks_per_second = 0;
  double scene_start = 0.0;
  uint32_t frame_count = 0;
};

enum class PresentedFrame { kIgnore, kMissing, kAccept };

constexpr PresentedFrame DecidePresentedFrame(bool tagged, uint64_t update, uint64_t first_update,
                                              uint32_t presented, bool recorded) {
  if (!tagged || update < first_update) return PresentedFrame::kIgnore;
  return recorded && update - first_update == presented ? PresentedFrame::kAccept : PresentedFrame::kMissing;
}

struct DeviceInfo {
  std::string api, adapter, driver;
};

struct Rect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};

struct Plane {
  const PlaneType* type = nullptr;
  Rect source;
  Rect crop;
  uint32_t pitch = 0;
  size_t offset = 0;
};

struct Camera {
  std::array<float, 16> world_to_view{}, view_to_clip{};
  std::optional<std::array<float, 2>> jitter;
};

struct GuideView {
  Camera camera;
  std::array<float, 3> position{};
  Rect resource, valid;
};

struct GuideFrame {
  GuideView current, previous;
};

struct Effect {
  std::string_view id, route;
  Rect resource, valid;
  std::vector<Plane> planes;
  std::string_view sampling_pattern;
  uint32_t ray_seed = 0;
  uint32_t trace_divisor = 0;
  uint64_t dispatch = 0;
  std::optional<uint64_t> previous_dispatch;
  const char* reset_reason = nullptr;
  std::optional<GuideFrame> guides;
  std::vector<uint8_t> pixels;
};

struct Frame {
  uint64_t id = 0, update = 0;
  Rect render;
  std::optional<Camera> camera, previous_camera;
  std::optional<std::array<float, 3>> sun_direction;
  std::optional<float> ambient_luma, sun_luma, exposure_bias;
  std::vector<Effect> effects;
};

// Writes frames, effects and planes in their supplied order. Row padding is
// discarded. A successful Finish publishes the only completion marker.
class TakeWriter {
 public:
  bool Open(const TakeSpec& spec, const DeviceInfo& device);
  bool CheckSpace(uintmax_t first_frame_bytes);
  bool Append(const Frame& frame);
  bool Finish();
  const std::string& error() const { return error_; }

 private:
  struct Chunk {
    size_t size;
    std::string sha256;
  };
  bool FlushChunk();
  bool Fail(std::string_view why);

  TakeSpec spec_;
  DeviceInfo device_;
  std::ofstream frames_;
  std::string frame_text_;
  std::vector<uint8_t> chunk_;
  std::vector<Chunk> chunks_;
  std::vector<const PlaneType*> plane_types_;
  std::string error_;
  uint32_t frame_count_ = 0;
  uint64_t last_frame_id_ = 0;
};

bool IsLowerHex(std::string_view text, size_t digits);

}  // namespace mcla::gpu::denoiser_capture
