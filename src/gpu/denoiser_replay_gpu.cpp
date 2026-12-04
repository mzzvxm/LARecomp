#include "denoiser_replay_gpu.h"

#include "device.h"
#include "host_passes.h"
#include "mc_engine/cinematic/capture_core.h"
#include "mc_engine/cinematic/director/json.h"
#include "settings_ui/sha256.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <rex/logging/log_category.h>

namespace mcla::gpu::denoiser_replay {
namespace {

namespace history = denoiser_history;
using denoiser_capture::Rect;
using mc::cinematic::director::Json;
using larecomp::settings_ui::Sha256;
using Layout = plume::RenderTextureLayout;
namespace Stage = plume::RenderBarrierStage;

size_t Align(size_t bytes, size_t alignment) { return (bytes + alignment - 1) & ~(alignment - 1); }

std::string_view Name(Route route) { return route == Route::kRaw ? "raw" : "owned"; }

std::string_view StoredFormat(plume::RenderFormat format) {
  switch (format) {
    case plume::RenderFormat::R16G16B16A16_FLOAT: return "rgba16_float";
    case plume::RenderFormat::R16G16B16A16_SNORM: return "rgba16_snorm";
    case plume::RenderFormat::R8G8B8A8_UNORM: return "rgba8_unorm";
    case plume::RenderFormat::R10G10B10A2_UNORM: return "rgb10a2_unorm";
    default: return {};
  }
}

bool Same(Rect a, Rect b) {
  return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

// Compare the current view and lens used by the live resolve. Jitter belongs
// to the native capture and is not part of the owned filter's view transform.
bool SameCamera(const denoiser_capture::Camera& a, const denoiser_capture::Camera& b) {
  const auto equal = [](float x, float y) { return std::abs(x - y) <= 1e-4f; };
  return std::ranges::equal(a.world_to_view, b.world_to_view, equal) &&
         std::ranges::equal(a.view_to_clip, b.view_to_clip, equal);
}

Json CameraMatrix(const auto& values) {
  auto json = Json::Array();
  for (float value : values) json.Push(double(value));
  return json;
}

std::string PoseId(const denoiser_capture::TakeSpec& spec, const LiveFrame& frame, double scene_time) {
  Json camera = Json::Object();
  camera.Set("world_to_view", CameraMatrix(frame.camera.world_to_view));
  camera.Set("view_to_clip", CameraMatrix(frame.camera.view_to_clip));
  camera.Set("projection_depth", "reversed_0_to_1");
  camera.Set("view_z_sign", "positive_ahead");
  Json scene = Json::Object();
  scene.Set("name", spec.scene_name);
  scene.Set("timestep_ms", double(spec.step_ticks) / double(spec.ticks_per_second) * 1000);
  scene.Set("time_seconds", scene_time);
  scene.Set("sun_direction_world", Json::Vec3(frame.sun_direction[0], frame.sun_direction[1], frame.sun_direction[2]));
  scene.Set("ambient_luma", double(frame.ambient));
  scene.Set("sun_luma", double(frame.sun));
  scene.Set("exposure_bias", double(frame.exposure));
  return Sha256(spec.scene_sha256 + scene.Dump() + camera.Dump());
}

std::string Packed(const void* data, size_t row_bytes, size_t pitch, size_t height) {
  std::string result(row_bytes * height, '\0');
  for (size_t row = 0; row < height; ++row) {
    std::memcpy(result.data() + row * row_bytes, static_cast<const char*>(data) + row * pitch, row_bytes);
  }
  return result;
}

bool WriteFile(const std::filesystem::path& path, std::string_view bytes) {
  std::ofstream file(path, std::ios::binary);
  file.write(bytes.data(), std::streamsize(bytes.size()));
  file.close();
  return bool(file);
}

}  // namespace

Session::Session(Device& device, FrameRing& frames, std::shared_ptr<const ReplaySpec> spec, std::string_view api,
                 std::optional<denoiser::Route> previous_route)
    : device_(device), frames_(frames), spec_(std::move(spec)), api_(api), last_route_(previous_route) {
  count_ = spec_->scene.frame_count;
  if (feeds()) {
    if (!reader_.Open(spec_->source)) {
      Fail(reader_.error());
      return;
    }
    const double live_step = double(spec_->scene.step_ticks) / double(spec_->scene.ticks_per_second);
    if (reader_.scene_hash() != spec_->scene.scene_sha256 || reader_.api() != api_ ||
        std::abs(reader_.step_seconds() - live_step) > 1e-9) {
      Fail("the source take's scene, API or fixed step differs from the live take");
      return;
    }
    count_ = reader_.frames().size();
    take_id_ = reader_.take_id();
  } else {
    const auto name = spec_->scene.directory.filename().u8string();
    take_id_.assign(reinterpret_cast<const char*>(name.data()), name.size());
  }
  seed_id_ = Sha256(spec_->scene.scene_sha256 + take_id_);
  std::error_code error;
  if (take_id_.empty() || !std::filesystem::create_directory(spec_->output, error)) {
    Fail("the comparison needs a native source identity and a new output directory");
    return;
  }
  index_.open(spec_->output / "frames.jsonl.partial", std::ios::binary);
  if (!index_) Fail("could not open the comparison index");
}

Session::~Session() {
  Poll();
  if (!done_ && !failed_) Fail("the tagged scene ended before all results completed");
  RetireCopies(recording_);
  for (auto& frame : pending_) RetireCopies(frame);
}

bool Session::Fail(std::string_view why) {
  if (!failed_) REXLOG_ERROR("[denoiser replay] {}{}", why, feeds() ? "; using live bounce" : "");
  failed_ = true;
  resolve_texture_ = nullptr;
  return false;
}

void Session::ReportEndOfInput() {
  if (feeds() && !failed_ && ordinal_ == count_ && !end_reported_) {
    REXLOG_INFO("[denoiser replay] source take finished; using live bounce");
    end_reported_ = true;
  }
}

bool Session::Prepare(const LiveFrame& live) {
  Poll();
  if (failed_ || done_ || ordinal_ >= count_) return false;
  if (recording_.work) return Fail("the bounce site ran twice before its tagged present");
  replace_history_ = false;
  if (history_work_) {
    const auto status = *history_work_;
    if (status == FrameWorkStatus::kRecording) return Fail("the previous replay recording has no submission acknowledgement");
    const bool discarded = status == FrameWorkStatus::kDiscarded;
    if (!history_.Complete(decision_, discarded ? history::Completion::kDiscarded : history::Completion::kSubmitted)) {
      return Fail("invalid replay history acknowledgement");
    }
    replace_history_ = discarded;
    history_work_.reset();
  }

  recording_.work = frames_.TrackWork();
  if (!recording_.work) return Fail("could not track the bounce recording");
  const double step = double(spec_->scene.step_ticks) / double(spec_->scene.ticks_per_second);
  const double time = spec_->scene.scene_start + double(ordinal_) * step;
  auto& source = recording_.source;
  if (feeds()) {
    source = reader_.frames()[ordinal_];
    if (source.tick - reader_.frames().front().tick != ordinal_ || std::abs(source.scene_time - time) > 1e-6 ||
        !Same(source.render, live.render) || !source.camera || !SameCamera(*source.camera, live.camera) ||
        (!source.skipped && (!Same(source.grid, live.grid) || source.trace_divisor != live.trace_divisor))) {
      recording_.rejection = "the source frame's ordinal, scene time, camera or grid differs from the live resolve";
      return false;
    }
  } else {
    source.id = live.id;
    source.tick = spec_->scene.first_update + ordinal_;
    source.pose = PoseId(spec_->scene, live, time);
    source.scene_time = time;
    source.render = live.render;
    source.grid = live.grid;
    source.trace_divisor = live.trace_divisor;
  }

  if (!feeds()) {
    decision_.mode = ordinal_ == 0 ? history::Mode::kClearAndRestart : history::Mode::kContinue;
    recording_.reason = ordinal_ == 0 ? "first-use" : "";
    return true;
  }
  history::FrameFacts facts;
  facts.id = source.id;
  facts.config.resource_size = {source.grid.width, source.grid.height};
  facts.config.rect_size = facts.config.resource_size;
  if (source.skipped) {
    facts.config.resource_size = {live.grid.width, live.grid.height};
    facts.config.rect_size = facts.config.resource_size;
    facts.availability = history::Availability::kSkipped;
  }
  if (!source.reset.empty()) {
    facts.invalidations = source.reset == "relight" ? history::Cause::kRelight : history::Cause::kCameraCut;
  }
  decision_ = history_.Prepare(facts);
  replace_history_ |= decision_.new_instance;
  recording_.previous_dispatch = decision_.last_submitted;
  recording_.reason = source.reset.empty() ? std::string(history::Name(decision_.primary)) : source.reset;
  if (decision_.mode == history::Mode::kSkip) return false;
  history_work_ = recording_.work;
  return true;
}

bool Session::Upload(plume::RenderCommandList& list, const std::array<HostImage*, 4>& images) {
  const Rect grid = recording_.source.grid;
  std::array<size_t, 4> offsets{}, pitches{};
  size_t bytes = 0;
  for (size_t i = 0; i < images.size(); ++i) {
    offsets[i] = Align(bytes, 512);
    pitches[i] = Align(size_t(grid.width) * kPixelBytes[i], 256);
    bytes = offsets[i] + pitches[i] * grid.height;
  }
  auto upload = device_.CreateBuffer(plume::RenderBufferDesc::UploadBuffer(bytes), "bounce replay upload");
  if (!upload) return Fail("could not allocate the native plane upload");
  auto* data = static_cast<uint8_t*>(upload->map());
  if (!data) return Fail("could not map the native plane upload");
  for (size_t i = 0; i < images.size(); ++i) {
    auto output = std::span(data + offsets[i], pitches[i] * grid.height);
    if (!reader_.CopyPlane(ordinal_, i, output, uint32_t(pitches[i]))) {
      upload->unmap();
      return Fail(reader_.error());
    }
    recording_.inputs[i] = Sha256(Packed(output.data(), size_t(grid.width) * kPixelBytes[i], pitches[i], grid.height));
  }
  upload->unmap();
  for (size_t i = 0; i < images.size(); ++i) {
    auto& image = *images[i];
    list.barriers(Stage::COPY, plume::RenderTextureBarrier{image.texture.get(), Layout::COPY_DEST});
    list.copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(image.texture.get()),
        plume::RenderTextureCopyLocation::PlacedFootprint(upload.get(), image.format, grid.width, grid.height,
            1, uint32_t(pitches[i] / kPixelBytes[i]), offsets[i]));
    list.barriers(Stage::GRAPHICS_AND_COMPUTE, plume::RenderTextureBarrier{image.texture.get(), Layout::SHADER_READ});
    image.layout = Layout::SHADER_READ;
  }
  frames_.Retire(std::move(upload));
  frames_.RetireAction([work = recording_.work, id = recording_.source.id] {
    if (FrameWorkCompleted(work)) REXLOG_INFO("[denoiser replay] source frame {} upload retired after its fence", id);
  });
  return true;
}

bool Session::Readback(plume::RenderCommandList& list, std::string_view name, plume::RenderTexture& texture,
                       plume::RenderFormat format, Layout layout, Rect rect) {
  const uint32_t pixel_bytes = plume::RenderFormatSize(format);
  if (!pixel_bytes) return Fail("unsupported readback format");
  const uint32_t row_bytes = rect.width * pixel_bytes, pitch = uint32_t(Align(row_bytes, 256));
  auto buffer = device_.CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(size_t(pitch) * rect.height),
                                     "bounce comparison readback");
  if (!buffer) return Fail("could not allocate a comparison readback");
  const plume::RenderBox box(rect.x, rect.y, rect.x + rect.width, rect.y + rect.height);
  list.barriers(Stage::COPY, plume::RenderTextureBarrier{&texture, Layout::COPY_SOURCE});
  list.copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(buffer.get(), format,
      rect.width, rect.height, 1, pitch / pixel_bytes, 0),
      plume::RenderTextureCopyLocation::Subresource(&texture), 0, 0, 0, &box);
  list.barriers(Stage::GRAPHICS_AND_COMPUTE, plume::RenderTextureBarrier{&texture, layout});
  recording_.copies.push_back({name, std::move(buffer), row_bytes, pitch, rect.width, rect.height, format});
  return true;
}

void Session::Filtered(plume::RenderCommandList& list, const HostImage& result,
                       const std::array<HostImage*, 4>& inputs, Route used, bool filter_recorded, bool history_read,
                       const denoiser::Plan& plan, const denoiser::Outcome& outcome) {
  if (failed_ || !recording_.work) return;
  recording_.raw = used == Route::kRaw;
  recording_.filter_recorded = filter_recorded;
  recording_.history_read = history_read;
  recording_.route_plan = plan;
  recording_.route_outcome = outcome;
  if (used != route()) {
    Fail("the used bounce route differed from the requested route");
    return;
  }
  if (recording_.raw) {
    for (size_t i = 0; i < inputs.size(); ++i) {
      const auto& image = *inputs[i];
      if (!Readback(list, kPlaneNames[i], *image.texture, image.format, image.layout, recording_.source.grid)) return;
    }
    recording_.filtered = true;
  } else {
    recording_.filtered = Readback(list, "owned", *result.texture, result.format, result.layout, recording_.source.grid);
  }
}

void Session::ResolveBegin(plume::RenderCommandList& list, plume::RenderTexture& texture, plume::RenderFormat format,
                           Layout layout, uint32_t width, uint32_t height, uint32_t samples) {
  if (failed_ || !recording_.filtered) return;
  if (samples != 1 || !width || !height || StoredFormat(format).empty()) {
    Fail("the live resolve crop needs a supported single-sample linear target");
    return;
  }
  const uint32_t w = std::min(192u, width), h = std::min(128u, height);
  resolve_rect_ = {(width - w) / 2, (height - h) * 2 / 3, w, h};
  resolve_format_ = format;
  resolve_layout_ = layout;
  if (Readback(list, "before", texture, format, layout, resolve_rect_)) resolve_texture_ = &texture;
}

void Session::ResolveEnd(plume::RenderCommandList& list) {
  if (!resolve_texture_) return;
  recording_.resolved = Readback(list, "resolved", *resolve_texture_, resolve_format_, resolve_layout_, resolve_rect_);
  resolve_texture_ = nullptr;
}

void Session::RetireCopies(Recorded& frame) {
  if (!FrameWorkSettled(frame.work)) {
    for (auto& copy : frame.copies) frames_.Retire(std::move(copy.buffer));
  }
}

void Session::Present(uint64_t tag) {
  Poll();
  if (failed_ || done_ || ordinal_ >= count_) return;
  namespace tags = mc::cinematic::capture;
  // The scene arms capture while the previous render can still be in flight.
  // Its untagged work is not a source update and cannot consume the first reset.
  if (!(tag & tags::kTagCapture)) {
    if (history_work_ && history_work_ == recording_.work) {
      if (!history_.Complete(decision_, history::Completion::kSkipped)) {
        Fail("could not discard a replay decision for an untagged frame");
      }
      history_work_.reset();
    }
    RetireCopies(recording_);
    recording_ = {};
    resolve_texture_ = nullptr;
    return;
  }
  if (!recording_.rejection.empty()) {
    Fail(recording_.rejection);
    return;
  }
  if ((tag & tags::kTagUpdateMask) != spec_->scene.first_update + ordinal_ || !recording_.work ||
      (!recording_.source.skipped && (!recording_.filtered || !recording_.resolved)) || pending_.size() >= 3) {
    Fail("the tagged update did not produce its scheduled bounce result");
    return;
  }
  pending_.push_back(std::move(recording_));
  recording_ = {};
  ++ordinal_;
}

bool Session::EndTake() {
  Poll();
  ReportEndOfInput();
  if (ordinal_ != count_ && !failed_) Fail("the tagged scene ended before every bounce frame arrived");
  return done_ || failed_;
}

bool Session::Write(Recorded& frame, size_t ordinal) {
  Json entry = Json::Object();
  entry.Set("ordinal", ordinal);
  entry.Set("source_frame_id", frame.source.id);
  entry.Set("source_tick", frame.source.tick);
  entry.Set("source_pose_id", frame.source.pose);
  entry.Set("source_scene_time", frame.source.scene_time);
  entry.Set("valid", !frame.source.skipped);
  entry.Set("requested_route", Name(route()));
  entry.Set("used_route", frame.source.skipped ? Json() : Json(Name(route())));
  entry.Set("reset_reason", frame.reason);
  entry.Set("last_accepted_source_frame", frame.previous_dispatch ? Json(*frame.previous_dispatch) : Json());
  entry.Set("filter_recorded", frame.filter_recorded);
  entry.Set("history_read", frame.history_read);
  if (!frame.source.skipped) {
    frame.route_outcome.submission = denoiser::Submission::kSubmitted;
    const auto selection = denoiser::Complete(frame.route_plan, frame.route_outcome);
    const auto handoff = denoiser::HistoryChange(last_route_, selection);
    entry.Set("denoiser_wanted", denoiser::Name(selection.wanted));
    entry.Set("denoiser_used", selection.used ? Json(denoiser::Name(*selection.used)) : Json());
    entry.Set("denoiser_reason", denoiser::Name(selection.reason));
    entry.Set("denoiser_handoff", handoff.changed);
    last_route_ = selection.used;
    REXLOG_INFO("[denoiser replay] ordinal {} wanted {} used {} reason {} handoff {}", ordinal,
                denoiser::Name(selection.wanted), selection.used ? denoiser::Name(*selection.used) : "none",
                denoiser::Name(selection.reason), handoff.changed);
  }
  auto& images = entry.Set("images", Json::Object());
  for (const auto& copy : frame.copies) {
    const plume::RenderRange read{0, size_t(copy.pitch) * copy.height}, no_write{0, 0};
    const void* data = copy.buffer->map(0, &read);
    if (!data) return Fail("could not map a completed comparison readback");
    const auto bytes = Packed(data, copy.row_bytes, copy.pitch, copy.height);
    copy.buffer->unmap(0, &no_write);
    const auto hash = Sha256(bytes);
    auto& json = images.Set(copy.name, Json::Object());
    json.Set("sha256", hash);
    json.Set("width", copy.width);
    json.Set("height", copy.height);
    json.Set("row_bytes", copy.row_bytes);
    if (copy.name == "owned" || copy.name == "bounce.signal" || copy.name == "before" || copy.name == "resolved") {
      const auto format = StoredFormat(copy.format);
      if (format.empty()) return Fail("unsupported observation plane format");
      const auto name = std::to_string(ordinal) + "-" + std::string(copy.name) + ".bin";
      if (!WriteFile(spec_->output / name, bytes)) return Fail("could not write a bounce observation plane");
      json.Set("file", name);
      json.Set("format", format);
    }
    if (frame.raw) {
      const size_t plane = size_t(std::ranges::find(kPlaneNames, copy.name) - kPlaneNames.begin());
      if (plane < kPlaneNames.size() && frame.inputs[plane] != hash) return Fail("raw GPU input differs from the native replay bytes");
    }
  }
  auto& inputs = entry.Set("native_upload_sha256", Json::Array());
  if (feeds() && !frame.source.skipped) for (const auto& hash : frame.inputs) inputs.Push(hash);
  index_ << entry.Dump() << '\n';
  if (!index_) return Fail("could not write a comparison record");
  REXLOG_INFO("[denoiser replay] ordinal {} source frame {} pose {} route {} valid {} filter recorded {} history read {} reset {}",
      ordinal, frame.source.id, frame.source.pose, Name(route()), !frame.source.skipped,
      frame.filter_recorded, frame.history_read, frame.reason);
  return true;
}

void Session::Poll() {
  if (failed_ || done_) return;
  while (!pending_.empty() && FrameWorkSettled(pending_.front().work)) {
    auto& frame = pending_.front();
    if (!FrameWorkCompleted(frame.work)) {
      Fail("the tagged bounce comparison recording was discarded");
      return;
    }
    if (!Write(frame, written_)) return;
    ++written_;
    pending_.pop_front();
  }
  if (written_ != count_) return;
  index_.close();
  if (!index_) {
    Fail("could not close the comparison index");
    return;
  }
  std::error_code error;
  std::filesystem::rename(spec_->output / "frames.jsonl.partial", spec_->output / "frames.jsonl", error);
  Json manifest = Json::Object();
  const auto name = spec_->output.filename().u8string();
  manifest.Set("take_id", std::string_view(reinterpret_cast<const char*>(name.data()), name.size()));
  auto& settings = manifest.Set("settings", Json::Object());
  settings.Set("score_source_take_id", take_id_);
  settings.Set("score_input_seed_id", seed_id_);
  manifest.Set("api", api_);
  manifest.Set("scene_sha256", spec_->scene.scene_sha256);
  auto& fixed = manifest.Set("fixed_step", Json::Object());
  fixed.Set("numerator", spec_->scene.step_ticks);
  fixed.Set("denominator", spec_->scene.ticks_per_second);
  manifest.Set("game_commit", spec_->scene.game_commit);
  manifest.Set("frames", written_);
  if (error || !WriteFile(spec_->output / "manifest.json.partial", manifest.Dump() + "\n")) {
    Fail("could not write the comparison completion marker");
    return;
  }
  std::filesystem::rename(spec_->output / "manifest.json.partial", spec_->output / "manifest.json", error);
  if (error) {
    Fail("could not publish the comparison completion marker");
    return;
  }
  done_ = true;
  REXLOG_INFO("[denoiser replay] completed {} {} results", written_, Name(route()));
}

}  // namespace mcla::gpu::denoiser_replay
