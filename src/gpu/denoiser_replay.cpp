#include "denoiser_replay.h"

#include "mc_engine/cinematic/director/json.h"
#include "settings_ui/sha256.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace mcla::gpu::denoiser_replay {
namespace {

using denoiser_capture::Rect;
using mc::cinematic::director::Json;
using larecomp::settings_ui::Sha256;
constexpr size_t kIndexBytes = 16u << 20;
// Opening a take verifies every chunk synchronously before the first upload.
constexpr uint32_t kMaxFrames = 16;
constexpr uint32_t kMaxEdge = 8192;
constexpr uint64_t kMaxPixels = 8192u * 4320u;

template <typename Bytes>
std::optional<Bytes> ReadFile(const std::filesystem::path& path, size_t limit, Bytes bytes = {}) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);
  if (error || !size || size > limit) return std::nullopt;
  std::ifstream file(path, std::ios::binary);
  if (!file) return std::nullopt;
  bytes.resize(size_t(size));
  if (!file.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(size)) ||
      file.peek() != std::char_traits<char>::eof() || file.bad()) return std::nullopt;
  return bytes;
}

bool Number(const Json& value, uint32_t& output) {
  if (!value.is_integer()) return false;
  const auto n = value.AsInt(-1);
  if (n < 0 || n > std::numeric_limits<uint32_t>::max()) return false;
  output = uint32_t(n);
  return true;
}

bool RectValue(const Json& value, Rect& rect) {
  return value.is_array() && value.size() == 4 &&
         Number(value.at(0), rect.x) && Number(value.at(1), rect.y) &&
         Number(value.at(2), rect.width) && Number(value.at(3), rect.height);
}

bool Equal(Rect a, Rect b) {
  return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

bool Grid(Rect rect) {
  return !rect.x && !rect.y && rect.width && rect.height &&
         rect.width <= kMaxEdge && rect.height <= kMaxEdge && uint64_t(rect.width) * rect.height <= kMaxPixels;
}

bool FloatArray(const Json& value, auto& output) {
  if (!value.is_array() || value.size() != output.size()) return false;
  for (size_t i = 0; i < output.size(); ++i) {
    if (!value.at(i).is_number()) return false;
    output[i] = float(value.at(i).AsNumber());
    if (!std::isfinite(output[i])) return false;
  }
  return true;
}

uint32_t PixelBytes(const Json& type) {
  const auto& format = type.Get("scalar_format").AsString();
  const auto& channels = type.Get("channels");
  if (!channels.is_array() || !channels.size() || channels.size() > 4 ||
      !type.Get("units").is_array() || type.Get("units").size() != channels.size() ||
      !type.Get("coordinate_space").is_array() || type.Get("coordinate_space").size() != channels.size() ||
      type.Get("convention").AsString().empty() || type.Get("validity").AsString().empty()) return 0;
  if (format == "f16") return 2 * uint32_t(channels.size());
  if (format == "f32" || format == "u32") return 4 * uint32_t(channels.size());
  return 0;
}

bool NativeType(size_t plane, const Json& type) {
  constexpr std::array<std::string_view, 4> formats{"f16", "f32", "f16", "f16"};
  constexpr std::array<std::array<std::string_view, 4>, 4> channels{{
      {"R", "G", "B", "A"}, {"Z"}, {"NX", "NY", "NZ", "roughness"}, {"distance", "validity"}}};
  constexpr std::array<std::array<std::string_view, 4>, 4> units{{
      {"scene_linear", "scene_linear", "scene_linear", "1"}, {"m"}, {"1", "1", "1", "1"}, {"m", "1"}}};
  constexpr std::array<std::array<std::string_view, 4>, 4> spaces{{
      {"none", "none", "none", "none"}, {"view_axis"}, {"view", "view", "view", "none"}, {"ray", "none"}}};
  if (type.Get("scalar_format").AsString() != formats[plane] || PixelBytes(type) != kPixelBytes[plane]) return false;
  const auto& names = type.Get("channels");
  for (size_t i = 0; i < names.size(); ++i) {
    if (names.at(i).AsString() != channels[plane][i] || type.Get("units").at(i).AsString() != units[plane][i] ||
        type.Get("coordinate_space").at(i).AsString() != spaces[plane][i]) return false;
  }
  constexpr std::array<std::string_view, 4> conventions{
      "pre-exposure diffuse irradiance term, multiplied by receiver albedo later; A is zero; miss uses the probe field",
      "positive_ahead; linear distance along the camera forward axis",
      "right/up/forward; signed unit view-space normal facing the camera; roughness is one",
      "ray length from the offset trace origin; 4096 is the probe fallback (miss or unusable hit); zero on skip"};
  constexpr auto traced = "bounce.view_depth Z > 0; trace skips sky, vehicle-marked pixels and excluded surfaces";
  constexpr std::array<std::string_view, 4> validity{
      traced, "zero means not traced; positive for both hits and misses", traced,
      "validity 1 means traced, including fallback; validity 0 means skipped"};
  return type.Get("convention").AsString() == conventions[plane] && type.Get("validity").AsString() == validity[plane];
}

bool ReadCamera(const Json& json, SourceFrame& frame) {
  if (!json.is_object()) return false;
  if (!json.size()) return true;
  auto& camera = frame.camera.emplace();
  if (json.Get("projection_depth").AsString() != "reversed_0_to_1" ||
      json.Get("view_z_sign").AsString() != "positive_ahead" ||
      !FloatArray(json.Get("world_to_view"), camera.world_to_view) ||
      !FloatArray(json.Get("view_to_clip"), camera.view_to_clip)) return false;
  return !json.Has("jitter") || FloatArray(json.Get("jitter"), camera.jitter.emplace());
}

}  // namespace

bool TakeReader::Fail(std::string_view why) {
  if (error_.empty()) error_ = why;
  return false;
}

bool TakeReader::LoadChunk(size_t index) {
  if (index == cached_chunk_) return true;
  char digits[16];
  const auto end = std::to_chars(digits, digits + sizeof digits, index).ptr;
  const auto name = std::string(8 - (end - digits), '0') + std::string(digits, end) + ".bin";
  const auto& chunk = chunks_[index];
  cached_chunk_ = size_t(-1);
  auto data = ReadFile(directory_ / "chunks" / name, chunk.bytes, std::move(chunk_data_));
  if (!data || data->size() != chunk.bytes) {
    return Fail("missing or truncated chunk");
  }
  const std::string_view bytes(reinterpret_cast<const char*>(data->data()), data->size());
  if (Sha256(bytes) != chunk.hash) return Fail("chunk hash mismatch");
  chunk_data_ = std::move(*data);
  cached_chunk_ = index;
  return true;
}

bool TakeReader::Open(const std::filesystem::path& directory) {
  *this = {};
  directory_ = directory;
  const auto validate = [&]() -> bool {
    std::string json_error;
    auto manifest_text = ReadFile<std::string>(directory / "manifest.json", mc::cinematic::director::kMaxLineBytes);
    Json manifest;
    if (!manifest_text || !Json::Parse(*manifest_text, &manifest, &json_error) ||
        !manifest.Get("schema_version").is_integer() ||
        manifest.Get("schema_version").AsInt(-1) != 1) {
      return Fail("missing or unsupported take manifest");
    }
    seed_id_ = Sha256(*manifest_text);
    take_id_ = manifest.Get("take_id").AsString();
    scene_hash_ = manifest.Get("scene_sha256").AsString();
    api_ = manifest.Get("api").AsString();
    const auto& step = manifest.Get("fixed_step");
    const auto num = step.Get("numerator").AsInt(-1), den = step.Get("denominator").AsInt(-1);
    if (take_id_.empty() || !denoiser_capture::IsLowerHex(scene_hash_, 64) || api_.empty() ||
        !step.Get("numerator").is_integer() || !step.Get("denominator").is_integer() || num <= 0 || den <= 0) {
      return Fail("invalid take identity or fixed step");
    }
    step_seconds_ = double(num) / double(den);
    const auto& index = manifest.Get("chunks");
    if (!index.is_array() || !index.size()) return Fail("missing chunk declarations");
    for (const auto& entry : index.items()) {
      if (entry.Get("codec").AsString() != "none") return Fail("unsupported chunk codec");
      uint32_t bytes, decoded;
      const auto& hash = entry.Get("sha256").AsString();
      if (!Number(entry.Get("stored_bytes"), bytes) || !bytes || bytes > denoiser_capture::kChunkBytes ||
          !Number(entry.Get("decoded_bytes"), decoded) || decoded != bytes || !denoiser_capture::IsLowerHex(hash, 64)) {
        return Fail("invalid chunk declaration");
      }
      chunks_.push_back({bytes, hash});
    }
    const auto& types = manifest.Get("plane_types");
    for (size_t i = 0; i < kPlaneNames.size(); ++i) {
      if (!NativeType(i, types.Get(kPlaneNames[i]))) return Fail("wrong native bounce plane type");
    }
    const auto frame_index = ReadFile<std::string>(directory / "frames.jsonl", kIndexBytes);
    if (!frame_index || frame_index->back() != '\n') {
      return Fail("missing or truncated frame index");
    }
    const auto& text = *frame_index;
    if (Sha256(text) != manifest.Get("frames_sha256").AsString()) return Fail("frame index hash mismatch");

    size_t chunk = 0;
    uint32_t offset = 0;
    for (size_t line = 0; line < text.size();) {
      const size_t next = text.find('\n', line);
      Json record;
      if (frames_.size() == kMaxFrames) return Fail("bounce replay is limited to 16 frames");
      if (!Json::Parse(std::string_view(text).substr(line, next - line), &record, &json_error)) {
        return Fail("invalid or oversized frame index");
      }
      line = next + 1;
      SourceFrame frame;
      const auto id = record.Get("frame_id").AsInt(-1), tick = record.Get("tick").AsInt(-1);
      if (!record.Get("frame_id").is_integer() || !record.Get("tick").is_integer() ||
          id < 0 || tick < 0 || (!frames_.empty() && (uint64_t(id) <= frames_.back().id ||
          uint64_t(tick) != frames_.back().tick + 1))) return Fail("repeated or unordered frame ID or nonconsecutive tick");
      frame.id = uint64_t(id);
      frame.tick = uint64_t(tick);
      frame.pose = record.Get("pose_id").AsString();
      const auto& time = record.Get("scene").Get("time_seconds");
      frame.scene_time = time.AsNumber(-1.0);
      if (frame.pose.empty() || !std::isfinite(frame.scene_time) || frame.scene_time < 0 ||
          !RectValue(record.Get("render_rect"), frame.render) || !Grid(frame.render) ||
          !ReadCamera(record.Get("camera"), frame)) return Fail("invalid frame pose or oversized render extent");
      frame.reset = record.Get("reset_reason").AsString();
      auto& stored = planes_.emplace_back();
      const auto& effects = record.Get("effects");
      if (!effects.is_array() || effects.size() > 1) return Fail("unsupported effect layout");
      frame.skipped = effects.size() == 0;
      if (!frame.skipped) {
        const auto& effect = effects.at(0);
        Rect valid;
        if (effect.Get("effect_id").AsString() != "bounce" || effect.Get("route").AsString() != "per_pixel_trace" ||
            !RectValue(effect.Get("resource_rect"), frame.grid) || !Grid(frame.grid) ||
            !RectValue(effect.Get("valid_rect"), valid) || !Equal(frame.grid, valid)) {
          return Fail("unsupported bounce layout or oversized extent");
        }
        const auto& metadata = effect.Get("metadata");
        if (!Number(metadata.Get("trace_divisor"), frame.trace_divisor) || !frame.trace_divisor ||
            metadata.Get("reset_reason").AsString() != frame.reset) return Fail("invalid bounce metadata");
        const auto& plane_list = effect.Get("planes");
        constexpr std::string_view auxiliary[] = {
            "bounce.guide_motion", "bounce.guide_normal_roughness", "bounce.guide_view_z", "bounce.sample_direction"};
        if (!plane_list.is_array() || plane_list.size() < kPlaneNames.size() ||
            plane_list.size() > kPlaneNames.size() + std::size(auxiliary)) return Fail("unsupported bounce plane list");
        std::vector<std::string_view> seen;
        for (const auto& plane : plane_list.items()) {
          const auto& name = plane.Get("plane_type").AsString();
          if (std::ranges::find(seen, name) != seen.end()) return Fail("duplicated bounce plane");
          seen.emplace_back(name);
          const size_t slot = size_t(std::ranges::find(kPlaneNames, name) - kPlaneNames.begin());
          if (slot == kPlaneNames.size() && std::ranges::find(auxiliary, name) == std::end(auxiliary)) {
            return Fail("unsupported bounce plane");
          }
          uint32_t row_bytes, width, height, x, y;
          Rect crop;
          const auto& extent = plane.Get("extent");
          const auto& origin = plane.Get("origin");
          const uint32_t pixel_bytes = PixelBytes(types.Get(name));
          if (!pixel_bytes || !extent.is_array() || extent.size() != 2 || !origin.is_array() || origin.size() != 2 ||
              !Number(extent.at(0), width) || !Number(extent.at(1), height) ||
              !Number(origin.at(0), x) || !Number(origin.at(1), y) || !Equal({x, y, width, height}, frame.grid) ||
              !RectValue(plane.Get("crop"), crop) || !Equal(crop, frame.grid) ||
              !Number(plane.Get("row_bytes"), row_bytes) || row_bytes != width * pixel_bytes) {
            return Fail("unsupported bounce plane layout or oversized extent");
          }
          uint32_t row = 0;
          const auto& spans = plane.Get("spans");
          for (const auto& part : spans.items()) {
            Span span{};
            if (!Number(part.Get("chunk_id"), span.chunk) || !Number(part.Get("byte_offset"), span.offset) ||
                !Number(part.Get("row_start"), span.row) || !Number(part.Get("row_count"), span.rows) ||
                chunk >= chunks_.size() || span.chunk != chunk || span.offset != offset ||
                span.row != row || !span.rows || span.rows > height - row ||
                uint64_t(span.rows) * row_bytes > chunks_[chunk].bytes - offset) {
              return Fail("truncated or invalid plane span");
            }
            if (slot < stored.size()) stored[slot].push_back(span);
            row += span.rows;
            offset += span.rows * row_bytes;
            if (offset == chunks_[chunk].bytes) {
              ++chunk;
              offset = 0;
            }
          }
          if (row != height) return Fail("truncated plane spans");
        }
        if (std::ranges::any_of(stored, [](const auto& spans) { return spans.empty(); })) return Fail("missing native bounce plane");
      }
      frames_.push_back(std::move(frame));
    }
    if (frames_.empty() || chunk != chunks_.size() || offset) return Fail("unused or truncated chunk spans");
    for (size_t i = 0; i < chunks_.size(); ++i) {
      if (!LoadChunk(i)) return false;
    }
    cached_chunk_ = size_t(-1);
    return true;
  };
  if (validate()) return true;
  frames_.clear();
  planes_.clear();
  return false;
}

bool TakeReader::CopyPlane(size_t frame, size_t plane, std::span<uint8_t> output, uint32_t pitch) {
  if (!error_.empty()) return false;
  if (frame >= frames_.size() || plane >= kPlaneNames.size() || frames_[frame].skipped) return Fail("invalid plane request");
  const auto grid = frames_[frame].grid;
  const size_t row_bytes = size_t(grid.width) * kPixelBytes[plane];
  if (pitch < row_bytes || uint64_t(pitch) * (grid.height - 1) + row_bytes > output.size()) {
    return Fail("invalid replay upload footprint");
  }
  for (const auto& span : planes_[frame][plane]) {
    if (!LoadChunk(span.chunk)) return false;
    for (uint32_t i = 0; i < span.rows; ++i) {
      std::memcpy(output.data() + size_t(span.row + i) * pitch,
                  chunk_data_.data() + span.offset + i * row_bytes, row_bytes);
    }
  }
  return true;
}

}  // namespace mcla::gpu::denoiser_replay
