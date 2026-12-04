#pragma once

#include "denoiser_take.h"

#include <array>
#include <span>

namespace mcla::gpu::denoiser_replay {

enum class Route { kRaw, kOwned };
struct ReplaySpec {
  denoiser_capture::TakeSpec scene;
  std::filesystem::path source, output;
  Route route = Route::kOwned;
};

inline constexpr std::array<std::string_view, 4> kPlaneNames{
    "bounce.signal", "bounce.view_depth", "bounce.view_normal", "bounce.hit"};
inline constexpr std::array<uint32_t, 4> kPixelBytes{8, 4, 8, 4};

struct SourceFrame {
  uint64_t id = 0, tick = 0;
  std::string pose, reset;
  denoiser_capture::Rect render, grid;
  std::optional<denoiser_capture::Camera> camera;
  double scene_time = 0.0;
  uint32_t trace_divisor = 0;
  bool skipped = false;
};

// Preflight validates all indexes, declarations and chunk hashes before exposing
// any frame. CopyPlane verifies a chunk again when opening it for playback.
class TakeReader {
 public:
  bool Open(const std::filesystem::path& directory);
  bool CopyPlane(size_t frame, size_t plane, std::span<uint8_t> output, uint32_t pitch);
  std::span<const SourceFrame> frames() const { return frames_; }
  const std::string& error() const { return error_; }
  const std::string& take_id() const { return take_id_; }
  const std::string& seed_id() const { return seed_id_; }
  const std::string& scene_hash() const { return scene_hash_; }
  const std::string& api() const { return api_; }
  double step_seconds() const { return step_seconds_; }

 private:
  struct Span {
    uint32_t chunk, offset, row, rows;
  };
  struct Chunk {
    uint32_t bytes;
    std::string hash;
  };
  bool Fail(std::string_view why);
  bool LoadChunk(size_t chunk);

  std::filesystem::path directory_;
  std::vector<Chunk> chunks_;
  std::vector<SourceFrame> frames_;
  std::vector<std::array<std::vector<Span>, kPlaneNames.size()>> planes_;
  std::vector<uint8_t> chunk_data_;
  size_t cached_chunk_ = size_t(-1);
  double step_seconds_ = 0;
  std::string take_id_, seed_id_, scene_hash_, api_, error_;
};

}  // namespace mcla::gpu::denoiser_replay
