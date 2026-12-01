// MCLA GPU renderer -- the passive LightManager. See light_manager.h; the rules (collecting, the checks) are in light_manager_rules.h and tested without a renderer.

#include "light_manager.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <string>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include "car_model_walk.h"
#include "descriptors.h"
#include "headlight_rig.h"
#include "light_text.h"
#include "local_shadow.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "shadow_atlas.h"
#include "upload.h"
#include "volumetrics_headlights.h"

namespace mcla::gpu {

namespace lm = larecomp::gpu::light_manager;

namespace {

constexpr const char* kPrefix = "[lights]";
// The census line names this many cars (the player's first, then the nearest: car_lights.h Build's order) in `[car-lights]` lines of their own.
constexpr uint32_t kCensusCars = 4;
// A copy of the lamp list this old is not the game's list any more (the volume's own limit: volumetrics_inputs.cpp).
constexpr std::chrono::milliseconds kMaxListAge{500};
// The upload's alignment (a constant buffer's).
constexpr uint64_t kUploadAlignment = 256;

using Clock = std::chrono::steady_clock;
using Carry = lm::ShadowCarry<larecomp::gpu::LocalShadowFrame>;

// A difference a check found, logged at once (the first few of each kind: SelfCheck decides).
void OnCheckFailed(lm::Check kind, const std::string& what) { REXLOG_WARN("{} self-check, {}: {}", kPrefix, lm::CheckName(kind), what); }

// The replay's atlas as the one light description says it: the sampler is the fixed point / clamp one the rig hands the lit shaders (local_shadow.cpp HandOver).
larecomp::gpu::ShadowAtlasInfo AtlasOf(const LocalShadowAtlas& a) {
  larecomp::gpu::ShadowAtlasInfo info;
  info.valid = a.valid;
  info.slot = a.slot;
  info.sampler = kSamplerPointClamp;
  info.width = a.width;
  info.height = a.height;
  info.tile_small = a.tile;  // the current single tile size
  return info;
}

std::array<uint32_t, lm::kRigLights> KeysOf(const HeadlightSet& set) {
  std::array<uint32_t, lm::kRigLights> keys{};
  for (uint32_t i = 0; i < set.count && i < keys.size(); ++i) {
    keys[i] = set.lights[i].car_key;
  }
  return keys;
}

// How long a scope took, added to the frame's cost.
class Cost {
 public:
  explicit Cost(Clock::duration* sum) : sum_(sum), start_(Clock::now()) {}
  ~Cost() { *sum_ += Clock::now() - start_; }
  Cost(const Cost&) = delete;
  Cost& operator=(const Cost&) = delete;

 private:
  Clock::duration* sum_;
  Clock::time_point start_;
};

}  // namespace

LightManager::LightManager() = default;
LightManager::~LightManager() = default;

void LightManager::Initialize(UploadRing& upload, HeadlightRig& rig, LocalShadow& shadow) {
  upload_ = &upload;
  rig_ = &rig;
  shadow_ = &shadow;
  Reset();
}

void LightManager::Shutdown() {
  Reset();  // the cars' source is switched off there too: the hook is one relaxed load again
  upload_ = nullptr;
  rig_ = nullptr;
  shadow_ = nullptr;
  atlas_ = nullptr;
}

void LightManager::Reset() {
  collector_.Reset();
  carry_.Clear();
  check_ = lm::SelfCheck{};
  check_.SetOnFail(&OnCheckFailed);
  list_.clear();
  list_seq_ = 0;
  cars_.SetEnabled(false);  // the hook notes nothing for the manager while it is not running (light_points.h Want)
  lamp_bodies_read_ = false;
  cars_on_ = false;
  car_frames_.clear();
  have_car_reference_ = false;
  point_lights_.clear();
  cars_now_ = car_lamps_on_ = car_point_lights_ = 0;
  active_ = false;
  begun_ = false;
  shadows_begun_ = false;
  flips_ = 0;
  block_ = headlight_rules::HeadlightConstants{};
  block_dirty_ = true;
  block_made_ = block_draws_ = 0;
  vol_pick_.Reset();
  volume_from_frame_ = false;
  volume_fills_ = 0;
  shadow_picks_ = 0;
  atlas_adopted_ = 0;
  volume_seen_ = false;
  presents_ = 0;
  frames_total_ = 0;
  grid_lamps_ = grid_headlights_ = 0;
  volume_lamp_count_ = volume_headlight_count_ = 0;
  uploads_ = 0;
  last_upload_offset_ = 0;
  upload_failed_ = 0;
  frame_cpu_ = {};
  window_ = Window{};
  lights_seen_ = false;
}

// ---------------------------------------------------------------------------
// the frame
// ---------------------------------------------------------------------------

void LightManager::BeginLights(uint64_t frame, uint32_t upload_slot) {
  const int every = larecomp::settings::mcla_gpu_lights_census.Get();
  const uint32_t flips = uint32_t(std::clamp(int(larecomp::settings::mcla_gpu_light_frame.Get()), 0, int(light_project::kFlipMask)));
  if ((every <= 0 && flips == 0 && !wanted_) || rig_ == nullptr || shadow_ == nullptr) {
    if (active_) {
      REXLOG_INFO("{} off (mcla_gpu_lights_census = {}, mcla_gpu_light_frame = {}, no consumer of the frame)", kPrefix, every, flips);
      Reset();
    }
    return;
  }
  if (!active_) {
    Reset();
    active_ = true;
    REXLOG_INFO("{} on (mcla_gpu_lights_census = {}, mcla_gpu_light_frame = {}{}, live): collects the headlight rig's lights, the replay's shadow views and the volume's street lamps into one frame "
                "every guest frame{}; consumers that are flipped (mcla_gpu_light_frame) read it instead of their own producers, with the same bytes",
                kPrefix, every, flips, wanted_ ? ", a consumer of the frame is on" : "",
                every > 0 ? std::format(", checks it against the headlight block and the volume's inputs, uploads {} bytes of GpuLights a frame, polls the cars' light points of all 19 kinds",
                                        sizeof(larecomp::gpu::GpuLightBuffer))
                          : std::string(" (no checks, no upload: the census is off)"));
  }
  if (flips != flips_) {
    REXLOG_INFO("{} flips (mcla_gpu_light_frame = {}): the headlight block {}, the volume's lights {}, the shadow replay's lights {}, shadow views from {}{}", kPrefix, flips,
                (flips & light_project::kFlipHeadlightBlock) != 0 ? "from the frame" : "from the rig", (flips & light_project::kFlipVolume) != 0 ? "from the frame" : "from the volume's producer",
                (flips & light_project::kFlipShadowLights) != 0 ? "from the frame" : "from the rig",
                (flips & light_project::kFlipAtlas) != 0 ? "the shadow atlas's published form (the replay records into the shared atlas)" : "the rig's carry",
                every > 0 ? " (each compared with the legacy producer's)" : "");
    flips_ = flips;
  }
  every_ = every;
  const bool cars = every > 0 || wanted_;  // the cars' light points are for the census and for a consumer of the cars' lamps (the light pass); the flips do not need them
  if (cars != cars_on_) {
    cars_.SetEnabled(cars);  // the hook now notes every kind of every car's light points; polled at the present
    lamp_bodies_read_ = false;
    cars_on_ = cars;
  }
  upload_slot_ = upload_slot;  // the latest list's: the upload is made at the present, into the slot that is being recorded
  if (begun_) {
    return;  // a second list of the same guest frame: the set is what it was
  }
  Cost cost(&frame_cpu_);
  begun_ = true;
  shadows_begun_ = false;
  block_dirty_ = true;
  volume_seen_ = false;
  volume_from_frame_ = false;
  if ((flips_ & light_project::kFlipVolume) == 0) {
    vol_pick_.Reset();  // the pick is not running: the next one after a flip starts at full weight, as a fresh producer's does
  }
  frame_ = frame;
  const double now_s = mc::cinematic::SceneClockNowMs(frame) * 1.0e-3;
  collector_.BeginFrame(uint32_t(frame), now_s, CurrentHeadlights());
}

void LightManager::BeginFrame(uint64_t frame, uint32_t upload_slot) {
  BeginLights(frame, upload_slot);  // a no-op when the Scene called it before the replay's BeginFrame
  if (!active_ || !begun_ || shadows_begun_) {
    return;
  }
  shadows_begun_ = true;
  Cost cost(&frame_cpu_);
  const HeadlightSet& set = CurrentHeadlights();
  // The maps the rig holds at this point are those of the last trigger, moved to this set by the car; the replay gave them up at its own BeginFrame if the frame before had no trigger.
  if (!Carry::Published(shadow_->Frame(), AtlasOf(shadow_->AtlasInfo()))) {
    carry_.Clear();
  }
  const std::array<uint32_t, lm::kRigLights> keys = KeysOf(set);
  const larecomp::gpu::LocalShadowFrame moved = carry_.ForSet(
      keys.data(), set.count, [](const larecomp::gpu::LocalShadowFrame& f, const uint32_t* old_keys, uint32_t old_count, const uint32_t* new_keys, uint32_t new_count) {
        return headlight_rules::RemapShadowViews(f, old_keys, old_count, new_keys, new_count);
      });
  const larecomp::gpu::ShadowAtlasInfo carried_atlas = carry_.has() ? carry_.atlas() : larecomp::gpu::ShadowAtlasInfo{};
  if (Serving(light_project::kFlipAtlas) && atlas_ != nullptr) {
    // Match the atlas's last published views to this frame's lights by ID and compare them with the remapped carry.
    std::array<uint64_t, lm::kRigLights> ids{};
    const uint32_t id_count = collector_.RigIds(ids.data());
    const larecomp::gpu::ShadowFrame adopted = shadow_atlas::RebindByIds(atlas_->published().frame, ids.data(), id_count);
    if (Checking()) {
      check_.Note(lm::Check::kShadowFrame, shadow_atlas::DiffShadowFrames(collector_.ShadowsFromLocal(moved.count != 0 ? &moved : nullptr, carried_atlas), adopted));
    }
    collector_.AdoptShadows(adopted);
    ++atlas_adopted_;
  } else {
    collector_.SetShadows(moved.count != 0 ? &moved : nullptr, carried_atlas);
  }
  block_dirty_ = true;
  CheckBlocks(lm::Check::kBlockBefore);
}

// The rig's headlight block (rows, reach box and views) is matched against the frame contents, and the projection bytes must also agree. This applies only while the
// census is on (the legacy producer's block is not made for a flipped block otherwise).
void LightManager::CheckBlocks(lm::Check kind) {
  if (!Checking()) {
    return;
  }
  const headlight_rules::HeadlightConstants& legacy = rig_->Block();
  lm::CheckHeadlightBlock(collector_.frame(), collector_.rig(), legacy, kind, &check_);
  light_project::CheckBlockBytes(collector_.frame(), legacy, lm::Check::kBlockBytes, &check_);
}

const headlight_rules::HeadlightConstants* LightManager::HeadlightBlock() {
  if (!Serving(light_project::kFlipHeadlightBlock) || !shadows_begun_) {
    return nullptr;  // not flipped, or the frame is not complete: the rig's own block
  }
  if (block_dirty_) {
    float camera[3];
    rig_->FrameCamera(camera);
    block_ = light_project::ProjectHeadlightBlock(collector_.frame(), camera);
    block_dirty_ = false;
    ++block_made_;
  }
  ++block_draws_;
  return &block_;
}

void LightManager::RefreshCarry() {
  // What headlight_rig::SetLocalShadows does at the replay's trigger: a copy of the views with the car key of each light of the set (and nothing when the replay has no map).
  const larecomp::gpu::ShadowAtlasInfo atlas = AtlasOf(shadow_->AtlasInfo());
  const larecomp::gpu::LocalShadowFrame& frame = shadow_->Frame();
  const std::array<uint32_t, lm::kRigLights> keys = KeysOf(CurrentHeadlights());
  carry_.Set(Carry::Published(frame, atlas) ? &frame : nullptr, atlas, keys.data(), CurrentHeadlights().count);
}

void LightManager::OnResolve(bool shadow_recorded) {
  if (!active_ || !begun_) {
    return;
  }
  const larecomp::gpu::ShadowAtlasInfo atlas = AtlasOf(shadow_->AtlasInfo());
  const larecomp::gpu::LocalShadowFrame& frame = shadow_->Frame();
  // A resolve that is not the replay's trigger changes nothing; the trigger hands the rig its maps (a recording, or a change of what is published: a day with no map hands none).
  if (!shadow_recorded && !carry_.Differs(frame, atlas)) {
    return;
  }
  Cost cost(&frame_cpu_);
  RefreshCarry();
  const bool have = Carry::Published(frame, atlas);
  const larecomp::gpu::ShadowAtlasInfo made_atlas = have ? atlas : larecomp::gpu::ShadowAtlasInfo{};
  if (Serving(light_project::kFlipAtlas) && atlas_ != nullptr) {
    // This frame's maps as the atlas published them (the trigger's own, not moved: the replay's lights are this frame's).
    const larecomp::gpu::ShadowFrame& adopted = atlas_->published().frame;
    if (Checking()) {
      check_.Note(lm::Check::kShadowFrame, shadow_atlas::DiffShadowFrames(collector_.ShadowsFromLocal(have ? &frame : nullptr, made_atlas), adopted));
    }
    collector_.AdoptShadows(adopted);
    ++atlas_adopted_;
  } else {
    collector_.SetShadows(have ? &frame : nullptr, made_atlas);
  }
  block_dirty_ = true;
  CheckBlocks(lm::Check::kBlockAfter);
}

// The game's lamp list as the hook's table has it: a new copy when the hook has published one since ours (true), none recent drops what we hold. The volume has its own copy and its
// own sequence number.
bool LightManager::RefreshList() {
  bool stale = false;
  bool changed = vol_lamps::Global().Latest(&list_, &list_seq_, &stale, kMaxListAge, vol_lamps::Table::Clock::now(), &list_garage_);
  if (stale) {
    changed = changed || !list_.empty();
    list_.clear();
    list_seq_ = 0;
  }
  return changed;
}

void LightManager::FillVolumeInputs(const volumetrics::VolFrameContext& context, uint32_t limit, bool lamps_on, bool heads_on, volumetrics::VolInputs* out,
                                    const std::vector<vol_lamps::GameLamp>* list) {
  if (!Serving(light_project::kFlipVolume)) {
    return;
  }
  Cost cost(&frame_cpu_);
  volume_seen_ = true;
  volume_from_frame_ = true;
  ++volume_fills_;
  if (volume_garage_ != context.garage) {
    volume_garage_ = context.garage;
    vol_pick_.Reset();
  }
  if (lamps_on) {
    const std::vector<vol_lamps::GameLamp> empty;
    if (list == nullptr) {
      RefreshList();
      list = list_garage_ == context.garage ? &list_ : &empty;
    }
    const volumetrics::PickResult& pick = vol_pick_.Update(*list, context, out->lamp_count, limit);
    collector_.SetPickedLamps(pick.records.data(), pick.weights.data(), pick.count, pick.listed);
  } else {
    vol_pick_.Reset();  // as the volume's own producer does when it does not read the lamps
    collector_.SetPickedLamps<vol_lamps::GameLamp>(nullptr, nullptr, 0, 0);
  }
  const LocalShadowAtlas& atlas = shadow_->AtlasInfo();
  grid_lamps_ = context.grid.lamps;
  grid_headlights_ = context.grid.headlights;
  collector_.NoteBudgets(atlas.slot, atlas.width, atlas.height, grid_lamps_, grid_headlights_);
  light_project::ProjectVolumeLamps(collector_.frame(), out);
  if (heads_on) {
    light_project::ProjectVolumeHeadlights(collector_.frame(), out);
  }
  volume_lamp_count_ = out->lamp_count;
  volume_headlight_count_ = out->headlight_count;
}

uint32_t LightManager::ShadowLights(local_shadow::Light out[4]) {
  if (!Serving(light_project::kFlipShadowLights)) {
    return 0;
  }
  ++shadow_picks_;
  return light_project::ProjectShadowLights(collector_.frame(), out);
}

uint32_t LightManager::RigLightCount() const { return light_project::RigLightsOf(collector_.frame()).count; }

void LightManager::CheckShadowLights(const local_shadow::Light* legacy, uint32_t legacy_count, const local_shadow::Light* from_frame, uint32_t from_frame_count) {
  if (!Checking()) {
    return;
  }
  Cost cost(&frame_cpu_);
  light_project::CheckShadowLights(legacy, legacy_count, from_frame, from_frame_count, &check_);
}

void LightManager::CheckVolumeBytes(const volumetrics::VolInputs& from_frame, const volumetrics::VolInputs& legacy) {
  if (!Checking()) {
    return;
  }
  Cost cost(&frame_cpu_);
  light_project::CheckVolumeBytes(from_frame, legacy, &check_);
}

void LightManager::NoteVolumeInputs(const volumetrics::VolFrameContext& context, const volumetrics::VolInputs& in, bool lamps_on, bool heads_on, uint32_t first_lamp) {
  if (!active_ || !begun_ || every_ <= 0) {
    return;  // only the census looks at what the volume was given
  }
  Cost cost(&frame_cpu_);
  volume_seen_ = true;
  const uint32_t first = std::min<uint32_t>(first_lamp, in.lamp_count);
  if (lamps_on && !volume_from_frame_) {
    // The game's list as the hook's table has it (the volume's own copy is private to it): a new copy when the hook has published one since ours. (Made from the frame, the volume's
    // lamps ARE the frame's: nothing to read back.)
    const bool changed = RefreshList();
    collector_.SetLamps(list_.data(), uint32_t(list_.size()), changed, in.lamps.data() + first, in.lamp_count - first);
  }
  const LocalShadowAtlas& atlas = shadow_->AtlasInfo();
  grid_lamps_ = context.grid.lamps;
  grid_headlights_ = context.grid.headlights;
  volume_lamp_count_ = in.lamp_count;
  volume_headlight_count_ = in.headlight_count;
  collector_.NoteBudgets(atlas.slot, atlas.width, atlas.height, grid_lamps_, grid_headlights_);
  lm::VolumeCheckSpec spec;
  spec.lamps_on = lamps_on;
  spec.heads_on = heads_on;
  spec.first_lamp = first;
  lm::CheckVolumeInputs(collector_.frame(), collector_, in, spec, [](const volumetrics::VolShadowView& v) { return volumetrics::UsableView(v); }, &check_);
}

void LightManager::OnPresent() {
  if (!active_ || !begun_) {
    return;
  }
  {
    Cost cost(&frame_cpu_);
    if (Checking() || wanted_) {
      lm::CheckFrameInvariants(collector_.frame(), collector_.has_previous() ? &collector_.previous() : nullptr, &check_);
    }
    if (Checking()) {
      Upload();  // the census's own run (a consumer of the frame reads Frame(), not this buffer)
    }
    if (cars_on_) {
      PollCars();  // the census, or a consumer of the cars' lamps (the light pass: police, head, rear lamps)
    }
    collector_.EndFrame();
  }
  ++presents_;
  ++frames_total_;
  const lm::Collector::Stats& st = collector_.stats();
  const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(frame_cpu_).count());
  ++window_.frames;
  window_.with_lights += st.headlights + st.lamps != 0 ? 1u : 0u;
  window_.with_volume += volume_seen_ ? 1u : 0u;
  window_.max_headlights = std::max(window_.max_headlights, st.headlights);
  window_.max_lamps = std::max(window_.max_lamps, st.lamps);
  window_.kept += st.slots_kept;
  window_.added += st.slots_added;
  window_.gone += st.slots_gone;
  window_.max_cars = std::max(window_.max_cars, cars_now_);
  window_.max_car_lamps_on = std::max(window_.max_car_lamps_on, car_lamps_on_);
  window_.max_point_lights = std::max(window_.max_point_lights, car_point_lights_);
  window_.car_frames += cars_now_ != 0 ? 1u : 0u;
  window_.cpu_ns += ns;
  window_.cpu_max_ns = std::max(window_.cpu_max_ns, ns);
  frame_cpu_ = {};
  begun_ = false;
  shadows_begun_ = false;
  if (every_ <= 0) {
    window_ = Window{};  // flips or a consumer only: nothing is logged, the window does not grow
    return;
  }
  if (!lights_seen_ && st.headlights + st.lamps != 0) {
    lights_seen_ = true;
    Census();  // the first frame with a light: the line is there at once, and the window starts again after it
  } else if (presents_ % uint64_t(every_) == 0) {
    Census();
  }
}

// CarLightsSource::Poll assembles car light records from the points the hook noted within the last 100 ms. The manager polls once a frame.
// The census counts police point lights from MakePointLights. The car light records stay outside the LightFrame; a consumer such as
// the deferred pass reads them through Cars and ranks them about the position supplied to SetCarReference.
void LightManager::PollCars() {
  const larecomp::gpu::car_lights::CarLightsFrame& frame = cars_.Poll(car_frames_, have_car_reference_ ? car_reference_ : nullptr);
  lamp_bodies_read_ = false;
  cars_now_ = frame.count;
  car_lamps_on_ = 0;
  point_lights_.clear();
  for (uint32_t i = 0; i < frame.count; ++i) {
    const larecomp::gpu::car_lights::Car& car = frame.cars[i];
    for (uint32_t k = 0; k < car.lamp_count; ++k) {
      car_lamps_on_ += car.lamps[k].on ? 1u : 0u;
    }
    larecomp::gpu::car_lights::MakePointLights(car, larecomp::gpu::car_lights::kFamiliesPolice, &point_lights_);
  }
  car_point_lights_ = uint32_t(point_lights_.size());
}

const car_lamp_body::Body* LightManager::LampBodies() {
  if (!lamp_bodies_read_) {
    lamp_bodies_.fill({});
    car_model_walk::ReadLampBodies(Cars(), lamp_bodies_.data());
    lamp_bodies_read_ = true;
    const uint64_t frame = Frame().frame;
    if (every_ > 0 && frame % uint64_t(every_) == 0) {
      for (uint32_t i = 0; i < Cars().count; ++i) {
        const auto& car = Cars().cars[i];
        if (!larecomp::gpu::car_lights::HasLitRearLamp(car)) continue;
        const auto& body = lamp_bodies_[i];
        REXLOG_INFO("[car-lamp-body] frame {} {} vehicle {:#x} object {:#x}: {}", frame, car.player ? "player" : (car.owned ? "racer" : "traffic"),
                    car.vehicle, car.object, body.half_length > 0.0f ? "pose and bounds" : (body.HasPose() ? "pose only" : "no pose"));
      }
    }
  }
  return lamp_bodies_.data();
}

void LightManager::Upload() {
  if (upload_ == nullptr) {
    return;
  }
  larecomp::gpu::GpuLightBuffer buffer;
  lm::BuildGpuLightBuffer(collector_.frame(), &buffer);
  const UploadSpan span = upload_->Allocate(upload_slot_, sizeof(buffer), kUploadAlignment);
  if (!span || span.cpu == nullptr) {
    ++upload_failed_;
    return;
  }
  std::memcpy(span.cpu, &buffer, sizeof(buffer));
  ++uploads_;
  last_upload_offset_ = span.offset;
}

// ---------------------------------------------------------------------------
// the census
// ---------------------------------------------------------------------------

void LightManager::Census() {
  const larecomp::gpu::LightFrame& f = collector_.frame();
  const lm::Collector::Stats& st = collector_.stats();
  const lm::SelfCheck::Window w = check_.TakeWindow();
  const double frames = window_.frames != 0 ? double(window_.frames) : 1.0;
  std::string checks;
  for (uint32_t i = 0; i < lm::kCheckCount; ++i) {
    if (w.checks[i] != 0) {
      checks += std::format("{}{} {}/{}", checks.empty() ? "" : ", ", lm::CheckName(lm::Check(i)), w.checks[i], w.bad[i]);
    }
  }
  const std::string check_text = w.Checks() == 0 ? std::string("no check made") : std::format("{} checks, {} differed ({}){}", w.Checks(), w.Bad(), checks,
                                                                                            w.first.empty() ? std::string() : "; first: " + w.first);
  const std::string atlas = f.shadow.atlas.valid ? std::format("{}x{} slot {}", f.shadow.atlas.width, f.shadow.atlas.height, f.shadow.atlas.slot) : std::string("none");
  REXLOG_INFO("{} census, frame {} (every {}): {} guest frames since the last line ({} with lights, {} with the volume's fill); now {} headlights ({} the player's) + {} lamps "
              "({} from the game's list of {} records, {} differ from their record, {} without one; the volume holds {} lamps and {} headlights, its budget {} / {}) in {} of {} slots, "
              "generation {}; in the window at most {} headlights and {} lamps, slots a frame {:.1f} kept, {:.2f} added, {:.2f} gone; shadows: {} lights read {} views (atlas {}); "
              "rankings: surface {}, volume {}, shadow {}; GPU buffer {} B uploaded {} times{} (last at +{} B); manager CPU {:.1f} us a frame (most {:.1f}); self-check: {}",
              kPrefix, f.frame, every_, window_.frames, window_.with_lights, window_.with_volume, st.headlights, st.player, st.lamps, st.from_list, st.listed, st.differs,
              st.unlisted, volume_lamp_count_, volume_headlight_count_, grid_lamps_, grid_headlights_, f.count, larecomp::gpu::kMaxLights, f.generation, window_.max_headlights,
              window_.max_lamps, double(window_.kept) / frames, double(window_.added) / frames, double(window_.gone) / frames, st.shadowed, st.views, atlas,
              f.role_count[uint32_t(larecomp::gpu::LightRole::kSurface)], f.role_count[uint32_t(larecomp::gpu::LightRole::kVolume)],
              f.role_count[uint32_t(larecomp::gpu::LightRole::kShadow)], sizeof(larecomp::gpu::GpuLightBuffer), uploads_,
              upload_failed_ != 0 ? std::format(", {} failed", upload_failed_) : std::string(), last_upload_offset_, double(window_.cpu_ns) / frames * 1.0e-3,
              double(window_.cpu_max_ns) * 1.0e-3, check_text);
  // The cars' lights (passive): what the last frame's points made, and the first few cars' own lines (FormatCensus: per kind the points seen, how many are on, the largest intensity).
  const larecomp::gpu::car_lights::CarLightsFrame& cars = cars_.Frame();
  REXLOG_INFO("{} car lights (LU-7, passive; the cars' frames are derived from their lamps: the renderer's own are not passed yet): {} cars in the last frame ({} points in, {} cars seen, {} dropped, "
              "{} joined to a renderer frame), {} lamps on, {} police point lights (what MakePointLights hands the picker); in the window at most {} cars, {} lamps on, {} police point lights, "
              "cars in {} of {} frames",
              kPrefix, cars.count, cars.points_in, cars.cars_seen, cars.cars_dropped, cars.frames_matched, car_lamps_on_, car_point_lights_, window_.max_cars, window_.max_car_lamps_on,
              window_.max_point_lights, window_.car_frames, window_.frames);
  for (uint32_t i = 0; i < cars.count && i < kCensusCars; ++i) {
    REXLOG_INFO("{}", larecomp::gpu::car_lights::FormatCensus(cars.cars[i]));
  }
  // The one picker (light_pick.h): the mode the rig and the replay pick in, the budget the consumers noted, and what the pickers hold now.
  const light_budget::LightBudget& b = pickers_.budget;
  REXLOG_INFO("{} picker (LU-3, mcla_gpu_light_pick = {}): budget: {} headlights, {} cars with shadow views ({} with a view for each lamp, at most {} views of {}x{}), the volume's grid reads {} lamps and "
              "{} headlights, street lamp shadow views {} (+{} spare: reserved); the headlight picker holds {} lights ({} with a place), the shadow picker {} cars",
              kPrefix, light_pick::ModeName(light_pick::ParseMode(light_text::LightPick().Get())), b.headlights, b.shadow_cars,
              b.shadow_lamp_cars, b.shadow_views, b.shadow_tile, b.shadow_tile, b.volume_lamps, b.volume_headlights, b.lamp_views, b.lamp_views_spare, pickers_.headlights.state_count(),
              pickers_.headlights.held_count(), pickers_.shadow_cars.held_count());
  // The flips: which consumers read the frame, how much they took from it, and how the byte compares of the projections came out (the checks' own counts are in the self-check
  // text above: block bytes, volume bytes, shadow lights).
  const auto flip_name = [&](uint32_t bit) { return (flips_ & bit) != 0 ? "the frame" : "its own producer"; };
  REXLOG_INFO("{} flips (LU-4, mcla_gpu_light_frame = {}): the headlight block reads {} ({} projections made, {} lit draws took one), the volume reads {} ({} fills from it, its lamp pick "
              "here picked {} of a budget of {}), the shadow replay reads {} ({} picks of its lights from it), the shadow views come from {} (LU-5: {} frames adopted{}); the projections are compared with "
              "the legacy producers' bytes every frame while the census is on: {}",
              kPrefix, flips_, flip_name(light_project::kFlipHeadlightBlock), block_made_, block_draws_, flip_name(light_project::kFlipVolume), volume_fills_,
              vol_pick_.picked().count, vol_pick_.room(), flip_name(light_project::kFlipShadowLights), shadow_picks_,
              (flips_ & light_project::kFlipAtlas) != 0 ? "the shadow atlas's published form" : "the rig's carry", atlas_adopted_,
              atlas_ != nullptr && atlas_->has_texture() ? ", " + atlas_->Describe() : std::string(),
              w.Checks() == 0 ? std::string("no check made") : std::format("{} differed in the window", w.Bad()));
  window_ = Window{};
}

}  // namespace mcla::gpu
