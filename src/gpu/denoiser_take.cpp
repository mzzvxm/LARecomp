#include "denoiser_take.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <numeric>
#include <unordered_set>
#include <utility>

#include "mc_engine/cinematic/director/json.h"
#include "settings_ui/sha256.h"

namespace mcla::gpu::denoiser_capture {
namespace {

using mc::cinematic::director::Json;
using larecomp::settings_ui::Sha256;

static_assert(std::endian::native == std::endian::little);
constexpr uint64_t kMaxJsonInteger = 999999999999999;

std::string ChunkName(size_t number) {
  char digits[16];
  const auto end = std::to_chars(digits, digits + sizeof digits, number).ptr;
  return std::string(8 - (end - digits), '0') + std::string(digits, end) + ".bin";
}

bool WriteFile(const std::filesystem::path& path, std::string_view bytes) {
  std::ofstream out(path, std::ios::binary);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  out.close();
  return bool(out);
}

Json Array(std::initializer_list<Json> elements) {
  auto out = Json::Array();
  for (const auto& element : elements) out.Push(element);
  return out;
}

Json RectJson(Rect r) {
  return Array({r.x, r.y, r.width, r.height});
}

bool Fits(Rect inner, Rect outer) {
  return inner.x >= outer.x && inner.y >= outer.y &&
         uint64_t(inner.x) + inner.width <= uint64_t(outer.x) + outer.width &&
         uint64_t(inner.y) + inner.height <= uint64_t(outer.y) + outer.height;
}

Json Strings(std::span<const std::string_view> values) {
  auto out = Json::Array();
  for (auto value : values) out.Push(value);
  return out;
}

Json Matrix(const std::array<float, 16>& values) {
  auto out = Json::Array();
  for (float value : values) out.Push(double(value));
  return out;
}

Json CameraJson(const std::optional<Camera>& camera, const std::optional<Camera>& previous = {}) {
  auto out = Json::Object();
  if (camera) {
    out.Set("world_to_view", Matrix(camera->world_to_view));
    out.Set("view_to_clip", Matrix(camera->view_to_clip));
    out.Set("projection_depth", "reversed_0_to_1");
    out.Set("view_z_sign", "positive_ahead");
    if (camera->jitter) out.Set("jitter", Array({double((*camera->jitter)[0]), double((*camera->jitter)[1])}));
  }
  if (previous) {
    out.Set("previous_world_to_view", Matrix(previous->world_to_view));
    out.Set("previous_view_to_clip", Matrix(previous->view_to_clip));
    if (previous->jitter) out.Set("previous_jitter", Array({double((*previous->jitter)[0]), double((*previous->jitter)[1])}));
  }
  return out;
}

bool FiniteCamera(const std::optional<Camera>& camera) {
  if (!camera) return true;
  const auto finite = [](float value) { return std::isfinite(value); };
  return std::ranges::all_of(camera->world_to_view, finite) &&
         std::ranges::all_of(camera->view_to_clip, finite);
}

Json GuideViewJson(const GuideView& view) {
  auto out = CameraJson(view.camera);
  out.Set("position_world_metres", Json::Vec3(view.position[0], view.position[1], view.position[2]));
  out.Set("resource_rect", RectJson(view.resource));
  out.Set("valid_rect", RectJson(view.valid));
  return out;
}

}  // namespace

bool IsLowerHex(std::string_view text, size_t digits) {
  return text.size() == digits && text.find_first_not_of("0123456789abcdef") == text.npos;
}

bool TakeWriter::Fail(std::string_view why) {
  if (error_.empty()) error_ = why;
  return false;
}

bool TakeWriter::Open(const TakeSpec& spec, const DeviceInfo& device) {
  if (!IsLowerHex(spec.game_commit, 40) || !IsLowerHex(spec.scene_sha256, 64) ||
      !spec.frame_count || !spec.step_ticks || !spec.ticks_per_second ||
      spec.step_ticks > kMaxJsonInteger || spec.ticks_per_second > kMaxJsonInteger ||
      !std::isfinite(spec.scene_start) || spec.directory.filename().empty() || device.api.empty() ||
      device.adapter.empty() || device.driver.empty()) {
    return Fail("incomplete take identity, fixed step or device details");
  }
  spec_ = spec;
  device_ = device;
  std::error_code error;
  if (!std::filesystem::create_directory(spec.directory, error)) {
    return Fail("could not create a new take directory");
  }
  if (!std::filesystem::create_directory(spec.directory / "chunks", error)) {
    return Fail("could not create the chunks directory");
  }
  frames_.open(spec.directory / "frames.jsonl", std::ios::binary);
  return frames_ ? true : Fail("could not open frames.jsonl");
}

bool TakeWriter::CheckSpace(uintmax_t first_frame_bytes) {
  if (!error_.empty()) return false;
  if (!frames_.is_open()) return Fail("could not check free space before opening the take");
  std::error_code error;
  const auto available = std::filesystem::space(spec_.directory, error).available;
  if (error || available == uintmax_t(-1)) return Fail("could not check free space for the take");
  if (first_frame_bytes > available / spec_.frame_count) return Fail("not enough free space for the take");
  return true;
}

bool TakeWriter::FlushChunk() {
  if (chunk_.empty()) return true;
  if (chunks_.size() == 100000000) return Fail("too many chunks");
  const std::string_view bytes(reinterpret_cast<const char*>(chunk_.data()), chunk_.size());
  if (!WriteFile(spec_.directory / "chunks" / ChunkName(chunks_.size()), bytes)) {
    return Fail("could not write a chunk");
  }
  chunks_.push_back({bytes.size(), Sha256(bytes)});
  chunk_.clear();
  return true;
}

bool TakeWriter::Append(const Frame& frame) {
  if (!error_.empty()) return false;
  if (!frames_.is_open() || frame_count_ == spec_.frame_count ||
      frame.update < spec_.first_update || frame.update - spec_.first_update != frame_count_ ||
      frame.id > kMaxJsonInteger || frame.update > kMaxJsonInteger ||
      (frame_count_ && frame.id <= last_frame_id_) ||
      !frame.render.width || !frame.render.height || frame.effects.empty() ||
      !FiniteCamera(frame.camera) || !FiniteCamera(frame.previous_camera)) {
    return Fail("missing or invalid frame metadata");
  }
  const double timestep = double(spec_.step_ticks) / double(spec_.ticks_per_second);
  const double scene_t = spec_.scene_start + frame_count_ * timestep;
  auto scene = Json::Object();
  scene.Set("name", spec_.scene_name);
  scene.Set("timestep_ms", timestep * 1000.0);
  scene.Set("time_seconds", scene_t);
  if (frame.sun_direction) {
    const auto& sun = *frame.sun_direction;
    scene.Set("sun_direction_world", Json::Vec3(sun[0], sun[1], sun[2]));
  }
  if (frame.ambient_luma) scene.Set("ambient_luma", double(*frame.ambient_luma));
  if (frame.sun_luma) scene.Set("sun_luma", double(*frame.sun_luma));
  if (frame.exposure_bias) scene.Set("exposure_bias", double(*frame.exposure_bias));
  auto pose_camera = frame.camera;
  if (pose_camera) pose_camera->jitter.reset();
  const std::string pose = Sha256(spec_.scene_sha256 + scene.Dump() + CameraJson(pose_camera).Dump());

  auto out = Json::Object();
  out.Set("frame_id", frame.id);
  out.Set("tick", frame.update);
  out.Set("pose_id", pose);
  const char* reset = frame.effects.front().reset_reason;
  out.Set("reset_reason", reset ? Json(reset) : Json());
  out.Set("render_rect", RectJson(frame.render));
  out.Set("camera", CameraJson(frame.camera, frame.previous_camera));
  out.Set("scene", std::move(scene));
  auto& effects = out.Set("effects", Json::Array());
  std::unordered_set<std::string_view> effect_names;
  for (const Effect& effect : frame.effects) {
    if (effect.id.empty() || effect.route.empty() || effect.planes.empty() ||
        effect.dispatch > kMaxJsonInteger || effect.previous_dispatch.value_or(0) > kMaxJsonInteger ||
        !effect.resource.width || !effect.resource.height || !Fits(effect.valid, effect.resource) ||
        !effect_names.insert(effect.id).second) {
      return Fail("invalid effect metadata");
    }
    auto& effect_json = effects.Push(Json::Object());
    effect_json.Set("effect_id", effect.id);
    effect_json.Set("route", effect.route);
    effect_json.Set("resource_rect", RectJson(effect.resource));
    effect_json.Set("valid_rect", RectJson(effect.valid));
    auto& planes = effect_json.Set("planes", Json::Array());
    std::unordered_set<std::string_view> plane_names;
    for (const Plane& plane : effect.planes) {
      if (!plane.type || !plane.source.width || !plane.source.height ||
          !Fits(plane.crop, {0, 0, plane.source.width, plane.source.height}) ||
          !plane_names.insert(plane.type->id).second) {
        return Fail("invalid plane metadata");
      }
      const uint64_t row_bytes = uint64_t(plane.source.width) * plane.type->pixel_bytes;
      if (!row_bytes || row_bytes > kChunkBytes || plane.pitch < row_bytes ||
          plane.offset > effect.pixels.size() ||
          uint64_t(plane.source.height - 1) * plane.pitch + row_bytes > effect.pixels.size() - plane.offset) {
        return Fail("invalid readback footprint");
      }
      const auto type = std::ranges::find(plane_types_, plane.type->id,
          [](const PlaneType* entry) { return entry->id; });
      if (type == plane_types_.end()) plane_types_.push_back(plane.type);
      else if (*type != plane.type) return Fail("two declarations used the same plane type name");
      auto& plane_json = planes.Push(Json::Object());
      plane_json.Set("plane_type", plane.type->id);
      plane_json.Set("extent", Array({plane.source.width, plane.source.height}));
      plane_json.Set("row_bytes", row_bytes);
      plane_json.Set("origin", Array({plane.source.x, plane.source.y}));
      plane_json.Set("crop", RectJson(plane.crop));
      auto& spans = plane_json.Set("spans", Json::Array());
      for (uint32_t row = 0; row < plane.source.height;) {
        if (chunk_.size() + row_bytes > kChunkBytes && !FlushChunk()) return false;
        const uint32_t rows = std::min(plane.source.height - row, uint32_t((kChunkBytes - chunk_.size()) / row_bytes));
        auto& span = spans.Push(Json::Object());
        span.Set("chunk_id", chunks_.size());
        span.Set("byte_offset", chunk_.size());
        span.Set("row_start", row);
        span.Set("row_count", rows);
        for (uint32_t y = 0; y < rows; ++y) {
          const uint8_t* begin = effect.pixels.data() + plane.offset + size_t(row + y) * plane.pitch;
          chunk_.insert(chunk_.end(), begin, begin + row_bytes);
        }
        row += rows;
      }
    }
    auto& metadata = effect_json.Set("metadata", Json::Object());
    metadata.Set("sampling_pattern", effect.sampling_pattern);
    metadata.Set("ray_seed", effect.ray_seed);
    metadata.Set("trace_divisor", effect.trace_divisor);
    metadata.Set("denoiser_frame_index", effect.dispatch);
    metadata.Set("last_successful_dispatch", effect.previous_dispatch ? Json(*effect.previous_dispatch) : Json());
    metadata.Set("reset_reason", effect.reset_reason ? Json(effect.reset_reason) : Json());
    if (effect.guides) {
      auto& guides = metadata.Set("guides", Json::Object());
      guides.Set("current", GuideViewJson(effect.guides->current));
      guides.Set("previous", GuideViewJson(effect.guides->previous));
      guides.Set("matrix_layout", "column_major_column_vectors");
      guides.Set("jitter_convention", "sample_offset_in_guide_pixels_xy_down");
      guides.Set("motion_scale", Array({1, 1, 1}));
      guides.Set("denoising_range_metres", 3000);
      guides.Set("time_delta_ms", timestep * 1000.0);
    }
  }
  // Write only this record. Keep the exact bytes for the final digest.
  const size_t start = frame_text_.size();
  out.DumpTo(&frame_text_);
  frame_text_ += '\n';
  frames_.write(frame_text_.data() + start, static_cast<std::streamsize>(frame_text_.size() - start));
  if (!frames_) return Fail("could not write frames.jsonl");
  ++frame_count_;
  last_frame_id_ = frame.id;
  return true;
}

bool TakeWriter::Finish() {
  if (!error_.empty()) return false;
  if (frame_count_ != spec_.frame_count || (chunks_.empty() && chunk_.empty())) {
    return Fail("the take did not receive every frame");
  }
  if (!FlushChunk()) return false;
  frames_.close();
  if (!frames_) return Fail("could not close frames.jsonl");

  const uint64_t divisor = std::gcd(spec_.step_ticks, spec_.ticks_per_second);
  auto out = Json::Object();
  const auto name = spec_.directory.filename().u8string();
  out.Set("schema_version", 1);
  out.Set("take_id", std::string_view(reinterpret_cast<const char*>(name.data()), name.size()));
  out.Set("scene_sha256", spec_.scene_sha256);
  out.Set("game_commit", spec_.game_commit);
  out.Set("api", device_.api);
  out.Set("adapter", device_.adapter);
  out.Set("driver", device_.driver);
  auto& fixed = out.Set("fixed_step", Json::Object());
  fixed.Set("numerator", spec_.step_ticks / divisor);
  fixed.Set("denominator", spec_.ticks_per_second / divisor);
  out.Set("settings", Json::Object()).Set("mcla_gpu_rt_gi", spec_.gi_setting);
  auto& plane_types = out.Set("plane_types", Json::Object());
  for (const PlaneType* type : plane_types_) {
    auto& plane = plane_types.Set(type->id, Json::Object());
    plane.Set("scalar_format", type->scalar_format);
    plane.Set("channels", Strings(type->channels));
    plane.Set("units", Strings(type->units));
    plane.Set("coordinate_space", Strings(type->spaces));
    plane.Set("convention", type->convention);
    plane.Set("validity", type->validity);
  }
  auto& chunks = out.Set("chunks", Json::Array());
  for (const auto& chunk : chunks_) {
    auto& entry = chunks.Push(Json::Object());
    entry.Set("codec", "none");
    entry.Set("stored_bytes", chunk.size);
    entry.Set("decoded_bytes", chunk.size);
    entry.Set("sha256", chunk.sha256);
  }
  out.Set("frames_sha256", Sha256(frame_text_));

  const auto pending = spec_.directory / "manifest.json.part";
  if (!WriteFile(pending, out.Dump())) return Fail("could not write the manifest");
  std::error_code error;
  std::filesystem::rename(pending, spec_.directory / "manifest.json", error);
  return error ? Fail("could not publish the manifest") : true;
}

}  // namespace mcla::gpu::denoiser_capture
