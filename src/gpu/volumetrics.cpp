// MCLA GPU renderer -- volumetric light. See volumetrics.h.

#include "volumetrics.h"
#include "gfx_preset_apply.h"

#include "cpu_timing.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include "descriptors.h"
#include "device.h"
#include "draw_decode.h"
#include "draw_state.h"
#include "gpu_class.h"
#include "host_shaders.h"
#include "live_text.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "pass_timing.h"
#include "scene_noise.h"
#include "shaders.h"
#include "texture_bytes.h"
#include "vol_lamp_list.h"
#include "volumetrics_amortize.h"
#include "volumetrics_stable.h"
#include "world_clock.h"

namespace mcla::gpu {

namespace vol = volumetrics;

namespace {

constexpr const char* kPrefix = "[volumetrics]";
constexpr uint8_t kWriteRgb = uint8_t(plume::RenderColorWriteEnable::RED) | uint8_t(plume::RenderColorWriteEnable::GREEN) |
                              uint8_t(plume::RenderColorWriteEnable::BLUE);
constexpr plume::RenderFormat kVolumeFormat = plume::RenderFormat::R16G16B16A16_FLOAT;
constexpr plume::RenderTextureFlags kVolumeFlags = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;
constexpr uint32_t kMinRenderSize = 64;
// Frames without a volume before the images are given back (a clear noon, a menu: 2 s).
constexpr uint32_t kReleaseAfterFrames = 120;
constexpr uint32_t kIntervalFrames = 600;
// The haze's own in-scatter is the game's fog colour (PS c64) times this: a thickened fog has the game's colour, scaled down so that it is not a second fog.
constexpr float kHazeGain = 0.35f;

// The registers read: VS c16 gLightPosDir (the direction the sunlight travels), PS c39 gLightColor (the sun colour), VS c43 gReflectionParams (x:
// the wetness), VS c12-c15 the view inverse.
constexpr uint32_t kVsSunDirection = 16;
constexpr uint32_t kPsSunColor = 39;
constexpr uint32_t kVsReflection = 43;
// The sun shadow collector's registers: PS c63 ShaderGlobals (z: the fade), c64-c79 the four light matrices, c80-c87 the planes and boxes; its
// atlas is the fetch constant 15 (DepthTextureSampler0, byte 60 of the shared constants' table).
constexpr uint32_t kPsShaderGlobals = 63;
constexpr uint32_t kPsCollectorFirst = 64;
constexpr uint32_t kPsCollectorCount = 24;
constexpr uint32_t kCollectorAtlasFetch = 15;
// The fog quad (xrage_postfx PSBlendedHeightFog*NoPFog), by pixel shader identity: the colour it draws is PS c64 (SuperFogMaxColor, w: opacity).
constexpr uint64_t kFogInFogPs = 0x0E5798C2CF01820Bull;
constexpr uint64_t kFogAboveFogPs = 0x51A47627B1B209BFull;
constexpr uint32_t kPsFogColour = 64;
// The vertex constants' view inverse is taken as the frame's own camera once it matched the anchor's (shafts.cpp, the same numbers).
constexpr double kVsMatch = 5e-4;
constexpr double kVsMoved = 5e-3;
// A camera step that starts the history again: a teleport, a shot change.
constexpr float kCutStepMetres = 25.0f;
constexpr float kCutTurnRadians = 0.7f;
constexpr uint32_t kDrawCameraReads = 16;
// A frame this old at most is the collector's constants.
constexpr uint64_t kCollectorMaxAge = 3;

std::size_t CurrentStrengthIndex() {
  static LiveText strength_text("mcla_gpu_vol_strength");
  return vol::StrengthIndex(strength_text.Get());
}

float BankFloat(const uint8_t* bank, uint32_t reg, uint32_t comp) {
  return std::bit_cast<float>(LoadBe32(bank + reg * 16 + comp * 4));
}

bool PoseSane(const temporal::Mat4& w) {
  if (!temporal::Finite(w)) {
    return false;
  }
  if (std::fabs(w.m[0][3]) > 1e-3 || std::fabs(w.m[1][3]) > 1e-3 || std::fabs(w.m[2][3]) > 1e-3 || std::fabs(w.m[3][3] - 1.0) > 1e-3) {
    return false;
  }
  for (int r = 0; r < 3; ++r) {
    const double length = std::sqrt(w.m[r][0] * w.m[r][0] + w.m[r][1] * w.m[r][1] + w.m[r][2] * w.m[r][2]);
    if (!(length > 0.98 && length < 1.02)) {
      return false;
    }
  }
  return true;
}

// The text of the setting, read through LiveText (the pause menu's thread writes the cvar's string while this one reads it).
LiveText& Setting() {
  static LiveText text("mcla_gpu_volumetrics");
  return text;
}

vol::Choice ReadChoice() { return vol::Resolve(gpu_class::Current(), Setting().Get()); }

// A colour constant of the game: finite and not negative; a draw whose constants were never written (the first frame) reads any bit pattern, so a huge one is capped too.
float Usable(float x) { return std::isfinite(x) && x > 0.0f ? std::min(x, 64.0f) : 0.0f; }

vol::VolCamera CameraOf(const temporal::Camera& c) {
  vol::VolCamera cam;
  for (int i = 0; i < 3; ++i) {
    cam.pos[i] = float(c.position[i]);
    cam.right[i] = float(c.right[i]);
    cam.up[i] = float(c.up[i]);
    cam.forward[i] = float(c.forward[i]);
  }
  const temporal::Mat4& p = c.projection;
  cam.tan_x = float(1.0 / std::max(std::fabs(p.m[0][0]), 1e-9));
  cam.tan_y = float(1.0 / std::max(std::fabs(p.m[1][1]), 1e-9));
  return cam;
}

}  // namespace

Volumetrics::~Volumetrics() { Shutdown(); }

// ---------------------------------------------------------------------------
// start and end
// ---------------------------------------------------------------------------

uint32_t Volumetrics::ApplyVariant(uint32_t host_samples, bool merged) {
  return (merged ? kVMergedBase : kVApplyBase) + std::min(uint32_t(std::countr_zero(std::max(host_samples, 1u))), 3u);
}

std::string Volumetrics::VariantName(uint32_t variant) {
  switch (variant) {
    case kVInject: return "volumetrics inject";
    case kVIntegrate: return "volumetrics integrate";
    case kVCull: return "volumetrics lamp cull";
    case kVFused: return "volumetrics fused inject and integrate";
    default: break;
  }
  const bool merged = variant >= kVMergedBase;
  return std::format("{} apply {}x", merged ? "atmosphere" : "volumetrics",
                     1u << (variant - (merged ? kVMergedBase : kVApplyBase)));
}

void Volumetrics::Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes, EdramTargets& edram,
                             PassTiming& pass_timing) {
  device_ = &device;
  frames_ = &frames;
  heap_ = &heap;
  passes_ = &passes;
  edram_ = &edram;
  pass_timing_ = &pass_timing;
  shaders_failed_ = false;
  listed_ = false;
  built_ = false;
  // The layout, the shaders and the pipelines are made only where the setting resolves to something at the start (not on the Low class, where
  // `auto` is off): where it is off they would be compile work and memory for nothing. A live switch makes the layout and shaders in BeginFrame and
  // the pipelines in the background (HoldUntilBuilt).
  const vol::Choice choice = ReadChoice();
  if (vol::On(choice.level) && MakeLayoutAndShaders()) {
    ListPrecache(choice);
  } else {
    passes.precache().Note(std::format("volumetric light {}", vol::Describe(gpu_class::Current(), choice)), 0);
  }
}

bool Volumetrics::MakeLayoutAndShaders() {
  if (ready_) {
    return true;
  }
  if (shaders_failed_ || !device_ || !passes_ || !heap_) {
    return false;
  }
  cb_builder_.begin();
  cb_builder_.addByteAddressBuffer(0);  // t0, space 2: VolGpuConstants
  cb_builder_.end();
  uav_builder_.begin();
  uav_builder_.addReadWriteTexture(0);  // u0, space 3: the volume the pass writes
  uav_builder_.end();
  fused_uav_builder_.begin();
  fused_uav_builder_.addReadWriteTexture(0);             // scatter
  fused_uav_builder_.addReadWriteTexture(1);             // accumulated volume
  fused_uav_builder_.addReadWriteByteAddressBuffer(2);   // lamp tiles
  fused_uav_builder_.end();
  auto make_layout = [&](const plume::RenderDescriptorSetBuilder& output, const char* name) {
    plume::RenderPipelineLayoutBuilder builder;
    builder.begin(/*isLocal=*/false, /*allowInputLayout=*/false);
    builder.addDescriptorSet(heap_->texture_set_builder());  // set 0, space 0: Texture2D<float4>[]
    builder.addDescriptorSet(heap_->sampler_set_builder());  // set 1, space 1: SamplerState[]
    builder.addDescriptorSet(cb_builder_);                   // set 2, space 2: the constants
    builder.addDescriptorSet(output);                        // set 3, space 3: the outputs
    builder.addPushConstant(0, 4, sizeof(ComputePush), plume::RenderShaderStageFlag::COMPUTE);  // b0, space 4
    builder.end();
    return device_->CreatePipelineLayout(builder, name);
  };
  layout_ = make_layout(uav_builder_, "volumetrics layout");
  fused_layout_ = make_layout(fused_uav_builder_, "volumetrics fused layout");
  if (fused_layout_) {
    const HostShaderBlob cull = VolumetricsCullShader();
    const HostShaderBlob fused = VolumetricsFusedShader();
    cull_shader_ = device_->CreateShader(cull.data, cull.size, "main", cull.name);
    fused_shader_ = device_->CreateShader(fused.data, fused.size, "main", fused.name);
  }
  if (!fused_layout_ || !cull_shader_ || !fused_shader_) {
    REXLOG_ERROR("{} froxel amortization shaders or layout could not be made. Set mcla_gpu_vol_amortize=false for the full-rate path", kPrefix);
  }
  bool ok = layout_ != nullptr;
  if (ok) {
    const HostShaderBlob inject = VolumetricsInjectShader();
    const HostShaderBlob integrate = VolumetricsIntegrateShader();
    inject_shader_ = device_->CreateShader(inject.data, inject.size, "main", inject.name);
    integrate_shader_ = device_->CreateShader(integrate.data, integrate.size, "main", integrate.name);
    for (uint32_t i = 0; i < 2; ++i) {
      const HostShaderBlob apply = VolumetricsApplyShader(i != 0, false);
      apply_shaders_[i] = passes_->CreateShader(apply.data, apply.size, apply.name);
    }
    merged_layout_ = passes_->CreateLayout(sizeof(MergedPush), "atmosphere apply layout");
    if (merged_layout_) {
      for (uint32_t i = 0; i < 2; ++i) {
        const HostShaderBlob apply = VolumetricsApplyShader(i != 0, true);
        apply_shaders_[i + 2] = passes_->CreateShader(apply.data, apply.size, apply.name);
      }
    }
    ok = inject_shader_ && integrate_shader_ && apply_shaders_[0] && apply_shaders_[1];
  }
  if (!ok) {
    REXLOG_ERROR("{} the layout or a shader could not be made: no volumetric light this session", kPrefix);
    inject_shader_.reset();
    integrate_shader_.reset();
    cull_shader_.reset();
    fused_shader_.reset();
    fused_layout_.reset();
    for (auto& shader : apply_shaders_) {
      shader.reset();
    }
    merged_layout_.reset();
    layout_.reset();
    shaders_failed_ = true;
    return false;
  }
  ready_ = true;
  return true;
}

void Volumetrics::Shutdown() {
  // The host builder's functions name this object's shaders and layout: stop it first.
  if (passes_) {
    passes_->precache().Stop();
  }
  // The GPU is idle and the heap goes later: the slots are not handed back (SunShafts::Shutdown).
  for (auto& set : fused_sets_) {
    set.reset();
  }
  lamp_tiles_.reset();
  lamp_tile_bytes_ = 0;
  spare_grids_ = {};
  for (auto& image : scatter_) {
    image = HostImage{};
  }
  accum_ = HostImage{};
  capture_ = HostImage{};
  for (auto& pipeline : capture_pipelines_) pipeline.reset();
  for (auto& uav : uav_sets_) {
    uav = UavSet{};
  }
  for (auto& set : cb_set_) {
    set.reset();
  }
  for (auto& buffer : cb_) {
    buffer.reset();
  }
  for (auto& pipeline : pipelines_) {
    pipeline.reset();
  }
  inject_shader_.reset();
  integrate_shader_.reset();
  cull_shader_.reset();
  fused_shader_.reset();
  fused_layout_.reset();
  for (auto& shader : apply_shaders_) {
    shader.reset();
  }
  merged_layout_.reset();
  layout_.reset();
  ready_ = false;
  device_ = nullptr;
  frames_ = nullptr;
  heap_ = nullptr;
  passes_ = nullptr;
  edram_ = nullptr;
  pass_timing_ = nullptr;
}

std::vector<uint32_t> Volumetrics::Variants() const {
  // The compute passes and the composite for the play view's colour target at 1x, 2x and 4x (the host's MSAA level), 8x when the device has it,
  // so that a switch of the level waits for no pipeline.
  std::vector<uint32_t> variants = {kVInject, kVIntegrate, ApplyVariant(1), ApplyVariant(2), ApplyVariant(4)};
  if (fused_layout_ && cull_shader_ && fused_shader_) {
    variants.push_back(kVCull);
    variants.push_back(kVFused);
  }
  if (edram_ && edram_->SupportedMsaaLevel(8) == 8) {
    variants.push_back(ApplyVariant(8));
  }
  if (merged_layout_ && apply_shaders_[2] && apply_shaders_[3]) {
    variants.push_back(ApplyVariant(1, true));
    variants.push_back(ApplyVariant(2, true));
    variants.push_back(ApplyVariant(4, true));
    if (edram_ && edram_->SupportedMsaaLevel(8) == 8) {
      variants.push_back(ApplyVariant(8, true));
    }
  }
  return variants;
}

void Volumetrics::ListPrecache(const vol::Choice& choice) {
  HostPrecache& precache = passes_->precache();
  uint32_t added = 0;
  for (const uint32_t variant : Variants()) {
    added += precache.Add(HostPrecache::Key(HostPrecache::kVolumetrics, variant), VariantName(variant),
                          [this, variant] { return MakePipeline(variant); })
                 ? 1u
                 : 0u;
  }
  listed_ = true;
  precache.Note(std::format("volumetric light {}", vol::Describe(gpu_class::Current(), choice)), added);
}

void Volumetrics::HoldUntilBuilt(Level* level) {
  if (built_) {
    return;
  }
  HostPrecache& precache = passes_->precache();
  const std::vector<uint32_t> variants = Variants();
  if (!listed_) {
    std::vector<HostPrecache::Item> fresh;
    for (const uint32_t variant : variants) {
      fresh.push_back({HostPrecache::Key(HostPrecache::kVolumetrics, variant), VariantName(variant), [this, variant] { return MakePipeline(variant); }});
    }
    listed_ = true;
    const uint32_t count = precache.AddLive("volumetric light", std::move(fresh));
    REXLOG_INFO("{} the volumetric light was off at the start: {} pipelines are made in the background, and the volume is drawn from the frame those are done",
                kPrefix, count);
  }
  // Not drawn until every pipeline is made (or has failed, which Pipeline says): a frame never waits for a compile.
  for (const uint32_t variant : variants) {
    if (!pipelines_[variant] && !pipeline_failed_[variant] && !precache.Ready(HostPrecache::Key(HostPrecache::kVolumetrics, variant))) {
      *level = Level::kOff;
      return;
    }
  }
  built_ = true;
}

std::unique_ptr<plume::RenderPipeline> Volumetrics::MakePipeline(uint32_t variant) {
  if (!device_ || !passes_) return nullptr;
  const std::string name = VariantName(variant);
  if (variant == kVInject) {
    return device_->CreateComputePipeline(plume::RenderComputePipelineDesc(layout_.get(), inject_shader_.get(), 8, 8, 1), name.c_str());
  }
  if (variant == kVIntegrate) {
    return device_->CreateComputePipeline(plume::RenderComputePipelineDesc(layout_.get(), integrate_shader_.get(), 8, 8, 1), name.c_str());
  }
  if (variant == kVCull || variant == kVFused) {
    const auto* shader = variant == kVCull ? cull_shader_.get() : fused_shader_.get();
    if (!fused_layout_ || !shader) return nullptr;
    return device_->CreateComputePipeline(plume::RenderComputePipelineDesc(fused_layout_.get(), shader, vol::kFusedSlices, 1, 1), name.c_str());
  }
  // The composite: into the scene colour (float16 RGBA) with the target's sample count, blend (ONE, SRC_ALPHA) on the colour, the alpha never written.
  const bool merged = variant >= kVMergedBase;
  const uint32_t samples = 1u << (variant - (merged ? kVMergedBase : kVApplyBase));
  const auto* shader = apply_shaders_[(merged ? 2 : 0) + (samples > 1 ? 1 : 0)].get();
  const auto* layout = merged ? merged_layout_.get() : &passes_->layout();
  if (!shader || !layout) return nullptr;
  plume::RenderBlendDesc blend = plume::RenderBlendDesc::Copy();
  blend.blendEnabled = true;
  blend.srcBlend = plume::RenderBlend::ONE;
  blend.dstBlend = plume::RenderBlend::SRC_ALPHA;
  blend.blendOp = plume::RenderBlendOperation::ADD;
  blend.srcBlendAlpha = plume::RenderBlend::ZERO;
  blend.dstBlendAlpha = plume::RenderBlend::ONE;
  blend.blendOpAlpha = plume::RenderBlendOperation::ADD;
  blend.renderTargetWriteMask = kWriteRgb;
  return passes_->CreatePipeline(*layout, *shader, plume::RenderFormat::R16G16B16A16_FLOAT, blend, samples,
                                 name.c_str());
}

plume::RenderPipeline* Volumetrics::Pipeline(uint32_t variant) {
  if (pipelines_[variant]) {
    return pipelines_[variant].get();
  }
  if (pipeline_failed_[variant]) {
    return nullptr;
  }
  // Made ahead when listed; a variant nobody listed (an 8x target) is made here.
  pipelines_[variant] = passes_->precache().Acquire(HostPrecache::Key(HostPrecache::kVolumetrics, variant), VariantName(variant),
                                                    [&] { return MakePipeline(variant); });
  if (!pipelines_[variant]) {
    pipeline_failed_[variant] = true;
    REXLOG_ERROR("{} the pipeline '{}' could not be made: no volumetric light this session in that configuration", kPrefix, VariantName(variant));
  }
  return pipelines_[variant].get();
}

void Volumetrics::BeginFrame(gbuffer::PauseFxView menu_view, bool capture) {
  capture_wanted_ = capture;
  captured_ = false;
  if (!capture && passes_ && capture_.texture) passes_->ReleaseImage(capture_);
  if (menu_view_ != menu_view) {
    ground_valid_ = false;
    fog_seen_ = false;
    std::fill_n(fog_colour_, 4, 0.0f);
    history_.valid = false;
  }
  if (gbuffer::PauseFxCameraChanged(previous_pause_, menu_view_, menu_view)) {
    have_previous_ = false;
    have_older_ = false;
    vs_pose_trusted_ = false;
  }
  previous_menu_view_ = menu_view_;
  menu_view_ = menu_view;
  census_every_ = uint32_t(std::max(0, larecomp::settings::mcla_gpu_vol_census.Get()));
  keep_cones_ = larecomp::settings::mcla_gpu_vol_keep_cones.Get();
  const bool stable = larecomp::settings::mcla_gpu_vol_stable.Get();
  const bool amortize = stable && larecomp::settings::mcla_gpu_vol_amortize.Get();
  if (amortize != amortize_ || stable != stable_) {
    history_.valid = false;
    REXLOG_INFO("{} froxel amortization {}", kPrefix, amortize ? "on" : "off");
  }
  stable_ = stable;
  amortize_ = amortize;
  view_ = uint32_t(std::clamp(larecomp::settings::mcla_gpu_vol_view.Get(), 0, 3));
  const vol::Choice choice = ReadChoice();
  Level level = choice.level;
  capture_off_ = level == Level::kOff;
  if (!ready_ && vol::On(level) && !shaders_failed_ && MakeLayoutAndShaders()) {
    REXLOG_INFO("{} the volumetric light was off at the start: its layout and shaders are made now", kPrefix);
  }
  if (!ready_ && vol::On(level)) {
    level = Level::kOff;  // the layout or a shader could not be made (MakeLayoutAndShaders said so)
  }
  if (uint32_t(level) != last_level_logged_) {
    last_level_logged_ = uint32_t(level);
    const vol::GridDesc grid = vol::GridFor(level);
    if (vol::On(level)) {
      REXLOG_INFO("{} volumetric light {} (mcla_gpu_volumetrics = {}: {}), live: {}x{}x{} froxels, {} lamps, {} headlights, {} m, history {}", kPrefix,
                  vol::Name(level), Setting().Get(), vol::Describe(gpu_class::Current(), choice), grid.nx, grid.ny, grid.nz, grid.lamps,
                grid.headlights, grid.far_m, (grid.temporal || amortize_) && larecomp::settings::mcla_gpu_vol_temporal.Get() ? "on" : "off");
    } else {
      REXLOG_INFO("{} volumetric light off (mcla_gpu_volumetrics = {}: {}), live", kPrefix, Setting().Get(), vol::Describe(gpu_class::Current(), choice));
    }
  }
  if (vol::On(level)) {
    HoldUntilBuilt(&level);
  }
  level_ = level;
  if (!vol::On(level_)) {
    // The guest hook that copies the game's lamp list (vol_lamp_list.h) only works while the volume is on: the producer turns it on at its first Fill.
    vol_lamps::SetWanted(false);
  }
}

bool Volumetrics::CaptureEmpty() const {
  return capture_off_ || outcome_ == Outcome::kWorld || outcome_ == Outcome::kGated ||
         outcome_ == Outcome::kTooSmall;
}

uint64_t Volumetrics::HeldBytes() const {
  const auto image_bytes = [](const HostImage& image) {
    return image.texture ? TextureBytes(image.width, image.height, 1, image.format) : 0u;
  };
  uint64_t bytes = lamp_tile_bytes_ + image_bytes(scatter_[0]) + image_bytes(scatter_[1]) +
                   image_bytes(accum_) + image_bytes(capture_);
  for (const auto& spare : spare_grids_) {
    bytes += spare.lamp_bytes + image_bytes(spare.scatter[0]) + image_bytes(spare.scatter[1]) + image_bytes(spare.accum);
  }
  return bytes;
}

void Volumetrics::RetireUav(UavSet& uav) {
  if (uav.set && frames_) {
    frames_->Retire(std::move(uav.set));
  }
  uav = UavSet{};
}

void Volumetrics::ReleaseResources() {
  if (!passes_ || !frames_) {
    return;
  }
  for (auto& set : fused_sets_) {
    if (set) frames_->Retire(std::move(set));
  }
  if (lamp_tiles_) frames_->Retire(std::move(lamp_tiles_));
  lamp_tile_bytes_ = 0;
  passes_->ReleaseImage(scatter_[0]);
  passes_->ReleaseImage(scatter_[1]);
  passes_->ReleaseImage(accum_);
  for (auto& uav : uav_sets_) {
    RetireUav(uav);
  }
  made_for_ = vol::GridDesc{};
  history_.valid = false;
}

bool Volumetrics::EnsureUavSet(uint32_t index, const HostImage& image) {
  UavSet& uav = uav_sets_[index];
  if (uav.set && uav.texture == image.texture.get()) {
    return true;
  }
  RetireUav(uav);
  uav.set = device_->CreateDescriptorSet(uav_builder_, 1, 0, "volumetrics output set");
  if (!uav.set) {
    return false;
  }
  uav.set->setTexture(0, image.texture.get(), plume::RenderTextureLayout::GENERAL, image.view.get());
  uav.texture = image.texture.get();
  return true;
}

bool Volumetrics::EnsureConstantSet(uint32_t slot) {
  if (slot >= kFramesInFlight) {
    return false;
  }
  if (cb_set_[slot]) {
    return true;
  }
  const uint64_t size = (sizeof(vol::VolGpuConstants) + 255u) & ~uint64_t(255u);
  cb_[slot] = device_->CreateBuffer(plume::RenderBufferDesc::UploadBuffer(size, plume::RenderBufferFlag::STORAGE), "volumetrics constants");
  if (!cb_[slot]) {
    return false;
  }
  cb_set_[slot] = device_->CreateDescriptorSet(cb_builder_, 1, 0, "volumetrics constants set");
  if (!cb_set_[slot]) {
    cb_[slot].reset();
    return false;
  }
  cb_set_[slot]->setBuffer(0, cb_[slot].get(), size);
  return true;
}

bool Volumetrics::EnsureLampTiles(const vol::GridDesc& grid) {
  if (lamp_tiles_) return true;
  if (!device_ || !scatter_[0].texture || !scatter_[1].texture || !accum_.texture) return false;
  const uint64_t bytes = uint64_t(vol::LampTiles(grid.nx)) * vol::LampTiles(grid.ny) * vol::LampTiles(grid.nz) * vol::kLampTileBytes;
  auto buffer = device_->CreateBuffer(
      plume::RenderBufferDesc::DefaultBuffer(bytes, plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS),
      "volumetrics lamp tiles");
  if (!buffer) return false;
  decltype(fused_sets_) sets;
  for (uint32_t i = 0; i < sets.size(); ++i) {
    auto& set = sets[i];
    set = device_->CreateDescriptorSet(fused_uav_builder_, 3, 0, "volumetrics fused output set");
    if (!set) return false;
    set->setTexture(0, scatter_[i].texture.get(), plume::RenderTextureLayout::GENERAL, scatter_[i].view.get());
    set->setTexture(1, accum_.texture.get(), plume::RenderTextureLayout::GENERAL, accum_.view.get());
    set->setBuffer(2, buffer.get(), bytes);
  }
  fused_sets_ = std::move(sets);
  lamp_tiles_ = std::move(buffer);
  lamp_tile_bytes_ = bytes;
  return true;
}

void Volumetrics::SwapGrid(GridResources& spare) {
  std::swap(made_for_, spare.grid);
  std::swap(scatter_, spare.scatter);
  std::swap(accum_, spare.accum);
  std::swap(uav_sets_, spare.uav);
  std::swap(fused_sets_, spare.fused);
  std::swap(lamp_tiles_, spare.lamp_tiles);
  std::swap(lamp_tile_bytes_, spare.lamp_bytes);
}

void Volumetrics::ReleaseSpareGrid(GridResources& spare) {
  if (!spare.grid.valid()) return;
  SwapGrid(spare);
  ReleaseResources();
  SwapGrid(spare);
}

bool Volumetrics::EnsureResources(const vol::GridDesc& grid) {
  if (!passes_ || !device_) return false;
  const uint32_t w = grid.atlas_width();
  const uint32_t h = grid.atlas_height();
  const auto matches = [&](const vol::GridDesc& old) {
    return old.nx == grid.nx && old.ny == grid.ny && old.nz == grid.nz && old.tiles_x == grid.tiles_x;
  };
  const bool same = matches(made_for_);
  if (!same) {
    if (gfx_preset::retain_scene_resources.load(std::memory_order_relaxed)) {
      // Keep the other preset's images and their descriptor sets intact. Reset the history below.
      auto spare = std::find_if(spare_grids_.begin(), spare_grids_.end(), [&](const auto& entry) { return matches(entry.grid); });
      if (spare == spare_grids_.end()) {
        spare = std::find_if(spare_grids_.begin(), spare_grids_.end(), [](const auto& entry) { return !entry.grid.valid(); });
        if (spare == spare_grids_.end()) {
          spare = spare_grids_.begin();
          ReleaseSpareGrid(*spare);
        }
      }
      SwapGrid(*spare);
    } else if (made_for_.valid()) {
      ReleaseResources();
    }
  }
  const bool ok = passes_->EnsureImage(scatter_[0], w, h, kVolumeFormat, "volumetrics scatter A", kVolumeFlags) &&
                  passes_->EnsureImage(scatter_[1], w, h, kVolumeFormat, "volumetrics scatter B", kVolumeFlags) &&
                  passes_->EnsureImage(accum_, w, h, kVolumeFormat, "volumetrics accumulated", kVolumeFlags);
  if (!ok) {
    ReleaseResources();
    return false;
  }
  const bool sets_ok = amortize_ ? EnsureLampTiles(grid) :
                                  EnsureUavSet(0, scatter_[0]) && EnsureUavSet(1, scatter_[1]) && EnsureUavSet(2, accum_);
  if (!sets_ok) {
    ReleaseResources();
    return false;
  }
  if (!same) {
    made_for_ = grid;
    history_.valid = false;  // a new grid has no history
    REXLOG_INFO("{} volumes {}x{} ({}x{}x{} froxels, {}x{} tiles): scatter x2 and accumulated, RGBA16F, {:.1f} MiB", kPrefix, w, h, grid.nx, grid.ny, grid.nz,
                grid.tiles_x, grid.tiles_y, double(HeldBytes()) / (1024.0 * 1024.0));
  }
  return true;
}

// ---------------------------------------------------------------------------
// what the draws tell
// ---------------------------------------------------------------------------

void Volumetrics::OnPreparedDraw(const ConstantBanks::Banks& banks, uint32_t ps_features, const uint8_t* shared_constants) {
  if ((ps_features & ShaderStore::FeatureBit(larecomp::shaderpack::kFeatureShadowFilter)) == 0 || !shared_constants) {
    return;
  }
  // A draw of the sun shadow collector (the pack's soft lookup variant exists only for these shaders). The first of the frame is read; its registers
  // are the same in every draw of a frame.
  if (collector_.valid && collector_.frame == frame_) {
    ++collector_.draws;
    return;
  }
  const uint8_t* ps = banks.ps.data();
  for (uint32_t r = 0; r < kPsCollectorCount; ++r) {
    for (uint32_t c = 0; c < 4; ++c) {
      collector_.regs[r][c] = BankFloat(ps, kPsCollectorFirst + r, c);
    }
  }
  collector_.shader_globals_z = BankFloat(ps, kPsShaderGlobals, 2);
  uint32_t atlas = 0;
  std::memcpy(&atlas, shared_constants + 4 * kCollectorAtlasFetch, sizeof(atlas));
  atlas &= 0x7FFFFFFFu;  // the gamma flag (TFETCH_GAMMA_BIT)
  collector_.atlas_slot = atlas == kNullTexture2DSlot ? vol::kNoSlot : atlas;
  collector_.frame = frame_;
  collector_.draws = 1;
  collector_.valid = true;
}

void Volumetrics::OnMainDraw(const temporal::MainMatch& match, const ConstantBanks::Banks& banks, uint64_t vs_identity, uint64_t ps_identity,
    uint32_t stencil_ids) {
  (void)vs_identity;
  if (!match) {
    return;
  }
  if (temporal::IsPauseView(match.samples)) {
    pause_view_ = true;  // the pause menu's, the race pause's, the garage's and the map's world (menu_world.h)
  } else {
    play_view_ = true;
  }
  if (ps_identity == kFogInFogPs || ps_identity == kFogAboveFogPs) {
    // The fog quad: its colour of this frame serves the next frame's haze (it is drawn after the first point).
    for (uint32_t c = 0; c < 4; ++c) {
      fog_colour_[c] = BankFloat(banks.ps.data(), kPsFogColour, c);
    }
    fog_seen_ = true;
    fog_frame_ = frame_;
  }
  if (anchor_seen_ || composite_seen_ || !match.color || first_point_seen_) {
    return;
  }
  NoteDrawCamera(match, banks);
  // The light of the frame is the one most colour draws before the first point carry (a draw whose shaders do not use a register leaves what an earlier
  // one set).
  ++main_draws_;
  LightRaw now;
  const uint8_t* ps = banks.ps.data();
  const uint8_t* vs = banks.vs.data();
  for (uint32_t i = 0; i < 3; ++i) {
    now[i] = LoadBe32(vs + kVsSunDirection * 16 + i * 4);
    now[3 + i] = LoadBe32(ps + kPsSunColor * 16 + i * 4);
  }
  now[6] = LoadBe32(vs + kVsReflection * 16);
  for (uint32_t i = 0; i < 16; ++i) {
    vs_view_inverse_[i] = LoadBe32(vs + 12 * 16 + i * 4);
  }
  ++vs_view_inverse_draws_;
  // A car's draws have no say in the frame's light (ao_light_rules.h).
  const float c16[3] = {BankFloat(banks.vs.data(), kVsSunDirection, 0), BankFloat(banks.vs.data(), kVsSunDirection, 1),
                        BankFloat(banks.vs.data(), kVsSunDirection, 2)};
  light_votes_.Note(now, stencil_ids, c16);
}

bool Volumetrics::HasPreviousCamera(bool pause) const {
  return have_previous_ && previous_frame_ + 1 == frame_ && previous_pause_ == pause && (!pause || pause_lens_steady_);
}

bool Volumetrics::IsPauseTransition(bool pause) const {
  if (pause) return menu_view_ == gbuffer::PauseFxView::kPause;
  return menu_view_ == gbuffer::PauseFxView::kPause || previous_menu_view_ == gbuffer::PauseFxView::kPause;
}

void Volumetrics::NoteDrawCamera(const temporal::MainMatch& match, const ConstantBanks::Banks& banks) {
  const bool pause = temporal::IsPauseView(match.samples);
  if (!match.depth || draw_camera_confirmed_ || draw_camera_reads_ >= kDrawCameraReads ||
      HasPreviousCamera(pause) || !IsPauseTransition(pause) ||
      (draw_camera_reads_ && draw_camera_bank_ == banks.vs_version)) {
    return;
  }
  ++draw_camera_reads_;
  draw_camera_bank_ = banks.vs_version;
  std::array<float, 64> vs;
  for (uint32_t i = 0; i < vs.size(); ++i) vs[i] = BankFloat(banks.vs.data(), i / 4, i % 4);
  const auto candidate = vol::ReadDrawCamera(vs);
  if (!candidate) return;
  // Two distinct draw banks must agree on the camera after removing their own model transforms.
  draw_camera_confirmed_ = draw_camera_ && draw_camera_samples_ == match.samples && vol::SameDrawCamera(*draw_camera_, *candidate);
  draw_camera_ = candidate;
  draw_camera_samples_ = match.samples;
}

void Volumetrics::OnAnchor(const ConstantBanks::Banks& banks) {
  anchor_seen_ = true;
  pause_lens_steady_ = false;
  if (play_view_ == pause_view_) {
    if (census_every_ == 1) {
      REXLOG_INFO("{} camera anchor frame {}: ambiguous views play {} pause {}, after depth {}", kPrefix, frame_, play_view_, pause_view_, first_point_seen_);
    }
    have_previous_ = false;
    have_older_ = false;
    vs_pose_trusted_ = false;
    return;
  }
  const bool pause = pause_view_;
  const uint8_t* ps = banks.ps.data();
  const float width = BankFloat(ps, 62, 0);
  const float height = BankFloat(ps, 62, 1);
  if (!(width >= 16.0f && width <= 16384.0f && height >= 16.0f && height <= 16384.0f)) {
    if (census_every_ == 1) {
      REXLOG_INFO("{} camera anchor frame {}: invalid size {}x{}", kPrefix, frame_, width, height);
    }
    have_previous_ = false;
    have_older_ = false;
    vs_pose_trusted_ = false;
    return;
  }
  temporal::Camera camera;
  const auto reject = temporal::ExtractCamera(ps, uint32_t(width + 0.5f), uint32_t(height + 0.5f), frame_, &camera);
  if (census_every_ == 1) {
    REXLOG_INFO("{} camera anchor frame {}: {} after depth {}, read {}, previous frame {} kind {}, FOV {:.6f} -> {:.6f}, "
                "near {:.5f} -> {:.5f}, far {:.2f} -> {:.2f}, lens step {:.6f} (limit {:.6f}), eye {:.3f},{:.3f},{:.3f}",
                kPrefix, frame_, pause ? "pause" : "play", first_point_seen_, temporal::RejectName(reject),
                previous_frame_, previous_pause_ ? "pause" : "play", previous_.fov_y, camera.fov_y, previous_.near_plane,
                camera.near_plane, previous_.far_plane, camera.far_plane, menu_world::LensStep(camera, previous_),
                menu_world::kLensSteadyStep, camera.position[0], camera.position[1], camera.position[2]);
  }
  if (reject != temporal::Reject::kNone) {
    have_previous_ = false;
    have_older_ = false;
    vs_pose_trusted_ = false;
    return;
  }
  if (census_every_ == 1 && used_draw_camera_) {
    REXLOG_INFO("{} camera at frame {}: draw vs anchor inverse delta {:.6f}, projection delta {:.6f}", kPrefix, frame_,
                temporal::MaxAbsDiff(draw_camera_->view_inverse, camera.view_inverse),
                temporal::MaxAbsDiff(draw_camera_->projection, camera.projection));
  }
  const bool same_kind = have_previous_ && previous_frame_ + 1 == frame_ && previous_pause_ == pause;
  pause_lens_steady_ = same_kind && pause && menu_world::LensSteady(true, menu_world::LensStep(camera, previous_));
  const bool menu_cut = same_kind && pause && (!pause_lens_steady_ || temporal::TestCut(camera, previous_, nullptr).fires);
  if (menu_cut) history_.valid = false;
  // Whether this frame's vertex constants held this frame's view inverse: trusted once they did in a frame the camera moved in, dropped as soon as
  // they differ (ao.cpp, shafts.cpp).
  if (same_kind && vs_view_inverse_draws_ != 0) {
    temporal::Mat4 vertex;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        vertex.m[r][c] = double(std::bit_cast<float>(vs_view_inverse_[r * 4 + c]));
      }
    }
    const double differs = temporal::MaxAbsDiff(vertex, camera.view_inverse);
    const double moved = temporal::MaxAbsDiff(camera.view_inverse, previous_.view_inverse);
    if (!(differs <= kVsMatch)) {
      vs_pose_trusted_ = false;
    } else if (moved >= kVsMoved) {
      vs_pose_trusted_ = true;
    }
  } else {
    vs_pose_trusted_ = false;
  }
  // The camera of the frame before the previous one, for the volume that has to guess this frame's camera (volumetrics_stable.h ExtrapolateCamera).
  have_older_ = same_kind && !menu_cut;
  if (have_older_) {
    cam_older_ = CameraOf(previous_);
  }
  previous_ = camera;
  previous_pause_ = pause;
  have_previous_ = true;
  previous_frame_ = frame_;
}

bool Volumetrics::PoseFromVertexConstants(vol::VolCamera* out) const {
  if (!vs_pose_trusted_ || vs_view_inverse_draws_ == 0) {
    return false;
  }
  temporal::Mat4 world;
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      world.m[r][c] = double(std::bit_cast<float>(vs_view_inverse_[r * 4 + c]));
    }
  }
  if (!PoseSane(world)) {
    return false;
  }
  for (int i = 0; i < 3; ++i) {
    out->right[i] = float(world.m[0][i]);
    out->up[i] = float(world.m[1][i]);
    out->forward[i] = float(-world.m[2][i]);
    out->pos[i] = float(world.m[3][i]);
  }
  return true;
}

// ---------------------------------------------------------------------------
// the frame's inputs
// ---------------------------------------------------------------------------

bool Volumetrics::GarageLit() {
  return view_context::UseStampedMenu() ? view_context::Current().garage : menu_world::GarageLighting();
}

uint64_t Volumetrics::LightScene() const { return ao_light::SceneOf(world_clock::HourJumps(), pause_view_); }

bool Volumetrics::ComputeLight(Light* out) const {
  *out = Light{};
  LightRaw pick;
  uint32_t with_it = 0;
  if (!ao_light::Pick(light_votes_, light_held_, LightScene(), GarageLit(), &pick, &with_it)) {
    return false;
  }
  float dir[3];
  float colour[3];
  for (int i = 0; i < 3; ++i) {
    dir[i] = std::bit_cast<float>(pick[i]);
    colour[i] = Usable(std::bit_cast<float>(pick[3 + i]));
  }
  const float wet = std::bit_cast<float>(pick[6]);
  if (!std::isfinite(dir[0]) || !std::isfinite(dir[1]) || !std::isfinite(dir[2])) {
    return false;
  }
  const double length = std::sqrt(double(dir[0]) * dir[0] + double(dir[1]) * dir[1] + double(dir[2]) * dir[2]);
  if (!(length > 0.9 && length < 1.1)) {
    return false;  // not a direction (no light constants in this draw)
  }
  // c16 is the direction the light travels: the sun is where it comes from.
  for (int i = 0; i < 3; ++i) {
    out->to_sun[i] = float(-double(dir[i]) / length);
    out->colour[i] = colour[i];
  }
  out->wetness = std::isfinite(wet) ? std::clamp(wet, 0.0f, 16.0f) : 0.0f;
  out->elevation = std::asin(std::clamp(double(out->to_sun[1]), -1.0, 1.0)) * 180.0 / 3.14159265358979323846;
  out->valid = true;
  return true;
}

void Volumetrics::FillCascades(vol::VolInputs* in) const {
  in->sun_valid = false;
  in->sun = vol::VolSun{};
  vol::VolSun sun;
  if (FillSun(&sun)) {
    in->sun = sun;
    in->sun_valid = true;
  }
}

bool Volumetrics::CurrentSun(vol::VolSun* sun, float* fade) const {
  if (!FillSun(sun)) {
    return false;
  }
  if (fade) {
    *fade = std::clamp(collector_.shader_globals_z, 0.0f, 1.0f);
  }
  return true;
}

bool Volumetrics::FillSun(vol::VolSun* out) const {
  *out = vol::VolSun{};
  if (!collector_.valid || collector_.frame + kCollectorMaxAge < frame_ || collector_.atlas_slot == vol::kNoSlot) {
    return false;
  }
  const float(*regs)[4] = collector_.regs;
  for (uint32_t r = 0; r < kPsCollectorCount; ++r) {
    for (uint32_t c = 0; c < 4; ++c) {
      if (!std::isfinite(regs[r][c])) {
        return false;
      }
    }
  }
  vol::VolSun& sun = *out;
  for (int i = 0; i < 3; ++i) {
    sun.right[i] = regs[85 - kPsCollectorFirst][i];
    sun.top[i] = regs[82 - kPsCollectorFirst][i];
  }
  for (uint32_t i = 0; i < vol::kMaxCascades; ++i) {
    vol::VolCascade& cascade = sun.cascades[i];
    for (uint32_t j = 0; j < 4; ++j) {
      for (uint32_t k = 0; k < 4; ++k) {
        cascade.rows[j][k] = regs[4 * i + j][k];
      }
    }
    cascade.box[0] = regs[86 - kPsCollectorFirst][i];
    cascade.box[1] = regs[87 - kPsCollectorFirst][i];
    cascade.box[2] = regs[83 - kPsCollectorFirst][i];
    cascade.box[3] = regs[84 - kPsCollectorFirst][i];
  }
  // A frame whose cascades are not drawn (night, a storm) may leave the registers as they were or empty: the boxes must have an extent.
  bool extent = false;
  for (uint32_t i = 0; i < vol::kMaxCascades; ++i) {
    extent = extent || (sun.cascades[i].box[1] > 0.0f && sun.cascades[i].box[3] > 0.0f);
  }
  if (!extent) {
    *out = vol::VolSun{};
    return false;
  }
  sun.cascade_count = vol::kMaxCascades;
  sun.atlas_slot = collector_.atlas_slot;
  return true;
}

void Volumetrics::FillDefaults(const Light& light, const vol::VolFrameContext& frame, vol::VolInputs* in) {
  namespace st = larecomp::settings;
  *in = vol::VolInputs{};
  vol::VolWorld& w = in->world;
  const float wet = vol::WetFactor(light.wetness);
  const float night = vol::NightFactor(float(light.elevation));
  const float fog_opacity = fog_seen_ ? std::clamp(fog_colour_[3], 0.0f, 1.0f) : 0.0f;
  // The look of the frame: the table of weathers by hours (volumetrics_rules.h LookFor). The debug cvars are multipliers on it (a ratio to the cvar's
  // default, so that the default leaves the table as it is).
  const vol::LookWeights weights = vol::LookWeightsFor(float(light.elevation), wet, fog_opacity);
  const vol::VolLook look = vol::LookFor(weights, st::mcla_gpu_vol_rain_scatter.Get() == "on");
  look_weights_ = weights;
  look_ = look;
  const auto ratio = [](double value, double reference, double highest) { return float(std::clamp(value / reference, 0.0, highest)); };
  const float sigma = look.sigma * float(std::clamp(st::mcla_gpu_vol_density.Get(), 0.0, 50.0));
  // The ground layer: the smoothed height of the ground under the camera (a hill above the layer is clear air), its depth and strength the look's.
  const float ground = frame.camera.pos[1] - 1.4f;
  ground_y_ = ground_valid_ ? ground_y_ + (ground - ground_y_) * 0.02f : ground;
  ground_valid_ = true;
  w.density[0] = sigma;
  w.density[1] = ground_y_;
  w.density[2] = look.ground_h * ratio(st::mcla_gpu_vol_ground_height.Get(), 40.0, 12.5);
  w.density[3] = look.ground_k * ratio(st::mcla_gpu_vol_ground_strength.Get(), 1.0, 20.0);
  const float elapsed = std::clamp(frame.elapsed_s, 0.0f, 0.25f);
  const float wind = float(std::clamp(st::mcla_gpu_vol_wind.Get(), 0.0, 50.0));
  wind_[0] += wind * elapsed;
  wind_[1] += 0.3f * wind * elapsed;
  w.noise[0] = float(std::clamp(st::mcla_gpu_vol_noise.Get(), 0.0, 1.0));
  w.noise[1] = 0.02f;
  w.noise[2] = std::fmod(wind_[0], 4096.0f);
  w.noise[3] = std::fmod(wind_[1], 4096.0f);
  for (int i = 0; i < 3; ++i) {
    w.sun_dir[i] = light.to_sun[i];
  }
  w.sun_dir[3] = 0.0f;
  // The sun: its colour (the game's c39) times how much sun there is at this height; nothing under the horizon or at noon.
  const float sun_strength = vol::SunStrength(float(light.elevation));
  for (int i = 0; i < 3; ++i) {
    w.sun_colour[i] = light.colour[i] * sun_strength;
  }
  w.sun_colour[3] = std::clamp(look.g_sun * ratio(st::mcla_gpu_vol_g_sun.Get(), 0.6, 1.6f), 0.0f, 0.95f);
  // The haze takes the game's fog colour (the fog quad's PS c64) scaled down: it is what a thickened fog looks like, not a second fog.
  for (int i = 0; i < 3; ++i) {
    w.haze_colour[i] = Usable(fog_colour_[i]) * kHazeGain;
  }
  w.haze_colour[3] = float(std::clamp(st::mcla_gpu_vol_far.Get(), 0.0, 1000.0));
  w.mix[0] = night;
  w.mix[1] = look.cap;  // the composite's soft limit (volumetrics_types.h VolWorld::mix)
  w.mix[2] = std::clamp(look.g_lamp * ratio(st::mcla_gpu_vol_g_lamp.Get(), 0.25, 3.8f), 0.0f, 0.95f);
  w.mix[3] = std::clamp(look.g_head * ratio(st::mcla_gpu_vol_g_head.Get(), 0.6, 1.6f), 0.0f, 0.95f);
  w.scale[0] = std::clamp(look.extinction * ratio(st::mcla_gpu_vol_extinction.Get(), 0.25, 4.0f), 0.0f, 1.0f);
  w.scale[1] = look.lamp_strength * float(std::clamp(st::mcla_gpu_vol_lamp_strength.Get(), 0.0, 50.0));
  w.scale[2] = look.head_strength * float(std::clamp(st::mcla_gpu_vol_head_strength.Get(), 0.0, 50.0));
  w.scale[3] = look.sun_strength * float(std::clamp(st::mcla_gpu_vol_sun_strength.Get(), 0.0, 50.0));
  if (!frame.garage) FillCascades(in);
  if (in->sun_valid) {
    w.sun_dir[3] = std::clamp(collector_.shader_globals_z, 0.0f, 1.0f);  // the collector's own fade: visibility lerp(lit, 1, z)
  }
  // The test lights (mcla_gpu_vol_test: 1 a street lamp, 2 a headlight): they stand where the camera looks, to see the beams of the passes with
  // no producer behind them. A lamp 8 m ahead and 4.5 m up, pointing down; a headlight 1.2 m under and 1 m beside the camera, pointing forward.
  const int test = larecomp::settings::mcla_gpu_vol_test.Get();
  const vol::VolCamera& c = frame.camera;
  if ((test & 1) != 0) {
    vol::VolLamp& lamp = in->lamps[in->lamp_count++];
    for (int i = 0; i < 3; ++i) {
      lamp.pos[i] = c.pos[i] + c.forward[i] * 8.0f;
      lamp.colour[i] = i == 0 ? 4.0f : (i == 1 ? 3.0f : 1.7f);  // the game's own scale: an intensity of 4 and a warm white
    }
    lamp.pos[1] += 4.5f;
    lamp.dir[0] = 0.0f;
    lamp.dir[1] = -1.0f;
    lamp.dir[2] = 0.0f;
    lamp.range = 25.0f;
    lamp.cos_outer = std::cos(62.0f * vol::kPi / 180.0f);
    lamp.cos_inner = std::cos(30.0f * vol::kPi / 180.0f);
    lamp.shadow_view = -1;
    lamp.shadow_view_b = -1;
  }
  if ((test & 2) != 0) {
    vol::VolLamp& lamp = in->headlights[in->headlight_count++];
    for (int i = 0; i < 3; ++i) {
      lamp.pos[i] = c.pos[i] + c.right[i] * 1.0f - c.up[i] * 1.2f;
      lamp.dir[i] = c.forward[i];
      lamp.colour[i] = i == 2 ? 1.6f : 2.0f;  // the game's own scale: its lit headlight points read 2.0
    }
    lamp.range = 70.0f;
    lamp.cos_outer = std::cos(38.0f * vol::kPi / 180.0f);
    lamp.cos_inner = std::cos(14.0f * vol::kPi / 180.0f);
    lamp.shadow_view = -1;
    lamp.shadow_view_b = -1;
  }
  if (test != 0) {
    // A test light needs something to show in: at least a hazy night's medium.
    w.density[0] = std::max(w.density[0], 0.004f);
  }
  in->valid = true;
}

// ---------------------------------------------------------------------------
// the first point: the mid-scene depth copy
// ---------------------------------------------------------------------------

void Volumetrics::PictureSize(const ResolveCache::Summary& summary, uint32_t* width, uint32_t* height) {
  *width = summary.dest_width;
  *height = summary.dest_height;
  if (summary.source) {
    *width = std::min(*width, summary.source->width);
    *height = std::min(*height, summary.source->height);
  }
}

bool Volumetrics::IsFirstPoint(const ResolveRecord& record, const ResolveCache::Summary& summary) const {
  // The ambient occlusion's trigger (ao.cpp Judge, shafts.cpp IsFirstPoint): the first copy of the main depth that is no end-of-scene copy, into
  // 078B0000, before the anchor, with a rectangle inside the picture.
  if (!summary.depth_copy || !summary.source || first_point_seen_) {
    return false;
  }
  const uint32_t samples = temporal::MainDepthSamples(summary.source_key);
  const bool pause = temporal::IsPauseView(samples);
  if (!temporal::IsPlayView(samples) && !pause) {
    return false;
  }
  if ((record.flags & kEventInsideEndTiling) || summary.clears_depth || summary.dest_address != kTriggerDestination || anchor_seen_ || composite_seen_) {
    return false;
  }
  uint32_t width = 0;
  uint32_t height = 0;
  PictureSize(summary, &width, &height);
  if (pause) {
    return menu_world::PauseFirstPointGeometry(summary.x0, summary.y0, summary.x1, summary.y1, width, height, summary.source->width, summary.source->height,
                                               EdramTargets::kHeightAlignment);
  }
  return summary.x0 == 0 && summary.y0 == 0 && summary.x1 > summary.x0 && summary.y1 > summary.y0 && uint32_t(summary.x1) <= width &&
         uint32_t(summary.y1) <= height;
}

EdramTargets::Target* Volumetrics::TargetOf(const EdramKey& key, plume::RenderCommandList* list) {
  const EdramTargets::Target* found = edram_->Find(key);
  if (!found || !found->texture) {
    return nullptr;
  }
  bool unset = false;
  return edram_->Get(key, found->height, found->scale, 0, list, &unset);
}

bool Volumetrics::OnResolve(const ResolveRecord& record, const ResolveCache::Summary& summary, plume::RenderCommandList* list, uint32_t frame_slot,
                            bool upscaler_running) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kVolumetrics);
  if (!list || !ready_ || !IsFirstPoint(record, summary)) {
    return false;
  }
  if (amortize_ && (!fused_layout_ || !cull_shader_ || !fused_shader_)) {
    return false;
  }
  first_point_seen_ = true;
  ++triggers_;
  outcome_ = Outcome::kNoCamera;
  const bool pause = temporal::IsPauseView(temporal::MainDepthSamples(summary.source_key));
  if (pause && (!pause_view_ || play_view_ || !gbuffer::IsPauseFx(menu_view_))) {
    outcome_ = Outcome::kWorld;
    return false;
  }
  const bool previous_usable = HasPreviousCamera(pause);
  const auto camera_path = vol::ChooseCamera(previous_usable, IsPauseTransition(pause),
                                            draw_camera_confirmed_ && draw_camera_samples_ == temporal::MainDepthSamples(summary.source_key));
  used_draw_camera_ = camera_path == vol::CameraPath::kDraw;
  if (!previous_usable) {
    if (census_every_ == 1) {
      REXLOG_INFO("{} camera {} frame {} at depth copy: samples {}, play {}, pause {}, anchor {}, previous valid {}, "
                  "previous frame {} adjacent {}, previous pause {} same view {}, pause lens steady {}, history {} at frame {}, "
                  "draw banks read {}, corroborated {}, draw samples {}",
                  kPrefix, used_draw_camera_ ? "from draws" : "refused", frame_,
                  temporal::MainDepthSamples(summary.source_key), play_view_, pause_view_, anchor_seen_, have_previous_,
                  previous_frame_, previous_frame_ + 1 == frame_, previous_pause_, previous_pause_ == pause, pause_lens_steady_,
                  history_.valid, history_frame_, draw_camera_reads_, draw_camera_confirmed_, draw_camera_samples_);
    }
  }
  if (camera_path == vol::CameraPath::kNone) {
    ++skipped_no_camera_;
    return false;
  }
  const menu_world::Lens lens = used_draw_camera_ ? menu_world::Lens{true, draw_camera_->near_plane, draw_camera_->volume.forward[1]}
                                                : menu_world::LensOf(&previous_);
  const auto world = pause ? menu_world::Classify(true, lens, (view_context::UseStampedMenu() ? view_context::Current().garage : menu_world::GarageLighting()))
                           : menu_world::World::kPlay;
  const bool garage = menu_world::GarageFxRuns(world, menu_view_);
  if (pause && !garage && !menu_world::PauseFxRuns(world, menu_view_)) {
    outcome_ = Outcome::kWorld;
    return false;
  }
  outcome_ = Outcome::kNoLight;
  Light light;
  if (garage) {
    // The indoor medium is lit by the garage's local lights. The TOD key
    // light is for shading surfaces and must not scatter as an outdoor sun.
    light.to_sun[1] = 1.0f;
    light.elevation = -90.0;
  } else if (!ComputeLight(&light)) {
    return false;
  }
  for (int i = 0; i < 3; ++i) {
    census_sun_[i] = light.to_sun[i];
  }
  census_sun_[3] = float(light.elevation);
  census_sun_valid_ = true;
  for (int i = 0; i < 3; ++i) {
    census_sun_colour_[i] = light.colour[i];
  }

  const vol::GridDesc grid = vol::ProofGrid(level_, amortize_ || larecomp::settings::mcla_gpu_vol_history_medium.Get(),
                                          float(larecomp::settings::mcla_gpu_vol_near.Get()));
  if (!grid.valid()) {
    return false;
  }
  uint32_t width = 0;
  uint32_t height = 0;
  PictureSize(summary, &width, &height);
  const Scale scale = summary.source->scale;
  Pending plan;
  plan.render[0] = scale.Edge(width);
  plan.render[1] = scale.Edge(height);
  if (plan.render[0] < kMinRenderSize || plan.render[1] < kMinRenderSize) {
    outcome_ = Outcome::kTooSmall;
    return false;
  }

  // The pause transition uses both the current pose and lens. The steady path
  // still uses the preceding anchor's lens and the best available pose.
  vol::VolCamera camera = used_draw_camera_ ? draw_camera_->volume : CameraOf(previous_);
  const bool current = used_draw_camera_ || PoseFromVertexConstants(&camera);
  // Where the vertex constants are not trusted the previous camera is a frame behind a moving one: the steady rules move it on by its own last step (a still camera stays
  // where it is; a cut, or an axis that turned half way round, is left alone).
  bool extrapolated = false;
  if (!current && stable_ && have_older_) {
    vol::VolCamera guess;
    if (vol::ExtrapolateCamera(cam_older_, camera, &guess)) {
      camera = guess;
      extrapolated = true;
    }
  }

  vol::VolFrameContext context;
  context.frame = frame_;
  context.level = level_;
  context.grid = grid;
  context.camera = camera;
  context.camera_is_current = current;
  context.render_width = plan.render[0];
  context.render_height = plan.render[1];
  context.upscaler = upscaler_running;
  context.garage = garage;
  // The time since the last volume: the scene clock's (the wall clock, or a take's frames times its step), so that a lamp's fade of 0.35 s and the haze's drift run at
  // the same speed at any frame rate; the first version counted the frames over 60 (a lamp faded in 88 ms at 240 FPS).
  const double clock_ms = mc::cinematic::SceneClockNowMs(frame_);
  context.elapsed_s = last_fill_frame_ != 0 && frame_ > last_fill_frame_ ? float(frame_ - last_fill_frame_) / 60.0f : 0.0f;
  if (stable_ && last_fill_frame_ != 0 && frame_ > last_fill_frame_ && last_fill_ms_ > 0.0 && clock_ms > last_fill_ms_) {
    context.elapsed_s = float(std::min((clock_ms - last_fill_ms_) * 1e-3, 5.0));
  }
  last_fill_frame_ = frame_;
  last_fill_ms_ = clock_ms;
  auto inputs = std::make_unique<vol::VolInputs>();
  FillDefaults(light, context, inputs.get());
  census_sun_fade_ = inputs->world.sun_dir[3];
  if (source_) {
    source_->Fill(context, inputs.get());
  }
  if (!inputs->valid) {
    outcome_ = Outcome::kNoLight;
    return false;
  }
  const float sun_energy = std::max({inputs->world.sun_colour[0], inputs->world.sun_colour[1], inputs->world.sun_colour[2]}) * inputs->world.scale[3];
  if (!vol::HasSomethingToShow(*inputs, sun_energy, 1e-4f)) {
    // A clear noon with no light on, a night with no lamp in the list: nothing is recorded.
    outcome_ = Outcome::kGated;
    ++gated_;
    return false;
  }
  const float far_override = float(std::clamp(larecomp::settings::mcla_gpu_vol_far.Get(), 0.0, 1000.0));
  if (far_override > 0.0f && inputs->world.haze_colour[3] == 0.0f) {
    inputs->world.haze_colour[3] = far_override;
  }

  const auto strength_index = CurrentStrengthIndex();
  inputs->world = vol::ScaleStrength(inputs->world, vol::kStrengthMultipliers[strength_index]);

  // The volumes and the constants' buffer first (a new grid has no history).
  if (!EnsureResources(grid) || !EnsureConstantSet(frame_slot)) {
    outcome_ = Outcome::kNotRecorded;
    if (!resources_failed_logged_) {
      resources_failed_logged_ = true;
      REXLOG_ERROR("{} the volumes or their constants could not be made: no volumetric light while that lasts (asked again every frame)", kPrefix);
    }
    return false;
  }

  // The history: last frame's volume at the previous camera, if it is the frame before, the same grid and no cut.
  const bool history_wanted = larecomp::settings::mcla_gpu_vol_temporal.Get() && grid.temporal;
  float step = 0.0f;
  float turn = 0.0f;
  bool cut = false;
  if (history_.valid) {
    for (int i = 0; i < 3; ++i) {
      const float d = camera.pos[i] - history_.camera.pos[i];
      step += d * d;
    }
    step = std::sqrt(step);
    const float cosine = camera.forward[0] * history_.camera.forward[0] + camera.forward[1] * history_.camera.forward[1] +
                         camera.forward[2] * history_.camera.forward[2];
    turn = std::acos(std::clamp(cosine, -1.0f, 1.0f));
    cut = step > kCutStepMetres || turn > kCutTurnRadians;
  }
  const bool hitch = amortize_ && clock_ms - history_clock_ms_ > 1000.0 * vol::kMaxFrameSeconds;
  // A view changing lenses is rendered fresh. The steady path begins its history
  // again on the first frame that would have drawn without the transition camera.
  const bool history_ok = history_wanted && history_.valid && !used_draw_camera_ && !history_from_draw_camera_ &&
                          history_frame_ + 1 == frame_ && history_level_ == level_ &&
                          history_strength_index_ == strength_index && history_.near_m == grid.near_m && !cut && !hitch;
  vol::HistoryUse use = history_;
  use.valid = history_ok;
  if (stable_) {
    // a time constant, and a move that is smoothed (volumetrics_stable.h): the noise of a frame does not pump with the steering and the history is as long in time at
    // 240 FPS as at 60
    const float dt = history_ok && clock_ms > history_clock_ms_ ? float((clock_ms - history_clock_ms_) * 1e-3) : 1.0f / 60.0f;
    motion_ = history_ok ? vol::HistoryMotion(motion_, vol::RawMotion(step, turn, dt), dt) : 0.0f;
    use.weight = vol::HistoryWeightFor(grid, history_ok, dt, motion_);
  } else {
    use.weight = vol::HistoryWeight(grid, history_ok, step, turn);
  }
  last_weight_ = use.weight;
  vol::VolGpuConstants constants;
  vol::MakeGpuConstants(grid, *inputs, camera, use, uint32_t(frame_), &constants);
  const bool use_history = use.valid && use.weight > 0.0f;
  if (amortize_) {
    constants.jitter[0] = vol::AmortizedJitter(uint32_t(frame_), 2, 0.618034f);
    constants.jitter[1] = vol::AmortizedJitter(uint32_t(frame_), 3, 0.414214f);
    constants.jitter[2] = vol::AmortizedJitter(uint32_t(frame_), 5, 0.732051f);
    if (use_history) vol::MarkLampChanges(history_lamps_, history_lamp_count_, constants);
  }
  plan.grid = grid;
  plan.far_m = constants.depth[1];
  plan.extinction_scale = inputs->world.scale[0];
  plan.cap = inputs->world.mix[1];
  const temporal::Mat4& p = used_draw_camera_ ? draw_camera_->projection : previous_.projection;
  plan.lin[0] = float(p.m[2][2]);
  plan.lin[1] = float(p.m[2][3]);
  plan.lin[2] = float(p.m[3][2]);
  plan.lin[3] = float(p.m[3][3]);
  plan.host_samples = summary.source->host_samples;
  plan.depth_sample = summary.host_sample;
  plan.depth = summary.source_key;
  plan.colour.base_tiles = temporal::kMainColorBase;
  plan.colour.pitch = temporal::kMainPitch;
  plan.colour.depth = 0;
  plan.colour.format = uint8_t(xe::ColorRenderTargetFormat::k_2_10_10_10_FLOAT);
  plan.colour.samples = summary.source_key.samples;
  // The pipelines of every pass first (a frame does not take the volume and then lose the composite).
  if (!Pipeline(amortize_ ? kVCull : kVInject) || !Pipeline(amortize_ ? kVFused : kVIntegrate) || !Pipeline(ApplyVariant(plan.host_samples))) {
    outcome_ = Outcome::kNotRecorded;
    return false;
  }
  const bool shadows = inputs->shadow_atlas_slot != vol::kNoSlot && inputs->shadow_view_count != 0;
  if (!RecordVolume(list, frame_slot, plan, constants, use_history, shadows)) {
    outcome_ = Outcome::kNotRecorded;
    return false;
  }
  recorded_this_frame_ = true;
  ++volumes_;
  if (current) {
    ++current_camera_;
  }
  if (extrapolated) {
    ++extrapolated_camera_;
  }
  history_.valid = true;
  history_from_draw_camera_ = used_draw_camera_;
  history_.camera = camera;
  if (amortize_) {
    history_lamp_count_ = constants.counts[0];
    std::copy_n(constants.lamps.begin(), history_lamp_count_, history_lamps_.begin());
  }
  // the headlights this volume was made with: the next frame's inject compares its own with them (a moving light leaves the history wrong where it was)
  history_.headlight_count = stable_ ? std::min(constants.counts[1], uint32_t(vol::kMaxHeadlights)) : 0u;
  for (uint32_t i = 0; i < history_.headlight_count; ++i) {
    history_.headlights[i] = constants.headlights[i];
  }
  history_.far_m = plan.far_m;
  history_.near_m = grid.near_m;
  history_.weight = 0.0f;
  history_frame_ = frame_;
  history_clock_ms_ = clock_ms;
  history_level_ = level_;
  history_strength_index_ = strength_index;
  parity_ ^= 1u;
  pending_ = plan;
  pending_.valid = true;  // the composite is still to be recorded
  outcome_ = Outcome::kSkyOnly;
  // CHECK: in menu views, verify the first eligible tile covers the full view once.
  anchor_ = pause ? shafts_anchor::Anchor::kMidScene : policy_.Choose(larecomp::settings::mcla_gpu_vol_early.Get());
  if (census_every_ == 1 && used_draw_camera_) {
    REXLOG_INFO("{} pause transition frame {}: {} lamps, {} headlights, planned composite at {}, history {}",
                kPrefix, frame_, constants.counts[0], constants.counts[1], shafts_anchor::AnchorName(anchor_), use_history);
  }
  if (pause && last_menu_run_ != menu_view_) {
    last_menu_run_ = menu_view_;
    REXLOG_INFO("{} first volume in {}, strength {}, lamps {}, headlights {}, {}x depth",
                kPrefix, garage ? "garage" : menu_view_ == gbuffer::PauseFxView::kPhoto ? "photo mode" : "pause world",
                vol::kStrengthWords[strength_index], constants.counts[0], constants.counts[1], plan.host_samples);
  }
  if (!first_logged_) {
    first_logged_ = true;
    REXLOG_INFO("{} the first volume: frame {}, level {}, strength {}, {}x{}x{} froxels, far {:.0f} m, {} lamps, {} headlights, {} shadow views, sun {}, camera {}, history {}, amortization {}, picture {}x{} ({} host "
                "samples); composited at {}; the debug cvars mcla_gpu_vol_* tune the look",
                kPrefix, frame_, vol::Name(level_), vol::kStrengthWords[strength_index], grid.nx, grid.ny, grid.nz, plan.far_m, constants.counts[0], constants.counts[1], constants.counts[2],
                inputs->sun_valid ? "through the cascades" : "unshadowed", current ? "this frame's" : "the previous frame's",
                use_history ? "on" : "off", amortize_ ? "on" : "off", plan.render[0], plan.render[1], plan.host_samples,
                shafts_anchor::AnchorName(anchor_));
  }
  return true;
}

bool Volumetrics::RecordVolume(plume::RenderCommandList* list, uint32_t frame_slot, const Pending& plan, const vol::VolGpuConstants& constants,
                               bool use_history, bool use_shadows) {
  if (!list || !heap_ || !pass_timing_ || frame_slot >= kFramesInFlight || !cb_[frame_slot]) return false;
  using Layout = plume::RenderTextureLayout;
  namespace Stage = plume::RenderBarrierStage;
  const vol::GridDesc& g = plan.grid;
  HostImage& write = scatter_[parity_];
  HostImage& read = scatter_[parity_ ^ 1u];
  // Moves images to their layouts in one barrier and notes it (the layout the next pass finds them in).
  auto transition = [&](plume::RenderBarrierStages stages, std::initializer_list<std::pair<HostImage*, Layout>> changes) {
    plume::RenderTextureBarrier barriers[3];
    uint32_t count = 0;
    for (const auto& change : changes) {
      barriers[count++] = plume::RenderTextureBarrier(change.first->texture.get(), change.second);
      change.first->layout = change.second;
    }
    list->barriers(stages, nullptr, 0, barriers, count);
  };

  // The constants: written into this frame slot's buffer (the slot's last use is finished: the FrameRing waited its fence).
  void* mapped = cb_[frame_slot]->map();
  if (!mapped) {
    return false;
  }
  std::memcpy(mapped, &constants, sizeof(constants));
  cb_[frame_slot]->unmap();

  ComputePush push = {};
  push.slots[0] = use_history ? read.slot : 0u;
  push.slots[1] = write.slot;
  push.slots[2] = (use_history ? 1u : 0u) | (use_shadows ? 2u : 0u);
  push.slots[3] = (stable_ ? (vol::kInjectFlagSliceLamps | vol::kInjectFlagSteadyHeads) : 0u) | (larecomp::settings::mcla_gpu_noise_blue.Get() ? vol::kInjectFlagBlueNoise : 0u);
  list->setComputePipelineLayout(amortize_ ? fused_layout_.get() : layout_.get());
  list->setComputeDescriptorSet(heap_->texture_set(), 0);
  list->setComputeDescriptorSet(heap_->sampler_set(), 1);
  list->setComputeDescriptorSet(cb_set_[frame_slot].get(), 2);
  if (amortize_) {
    pass_timing_->Mark(list, "vol cull");
    list->barriers(Stage::COMPUTE, plume::RenderBufferBarrier(lamp_tiles_.get(), plume::RenderBufferAccess::WRITE));
    transition(Stage::COMPUTE, {{&write, Layout::GENERAL}, {&accum_, Layout::GENERAL}});
    list->setComputeDescriptorSet(fused_sets_[parity_].get(), 3);
    list->setPipeline(Pipeline(kVCull));
    list->setComputePushConstants(0, &push, 0, sizeof(push));
    list->dispatch(vol::LampTiles(g.nx), vol::LampTiles(g.ny), vol::LampTiles(g.nz));

    pass_timing_->Mark(list, "vol inject + integrate");
    // Both stages access the mask through its UAV descriptor.
    list->barriers(Stage::COMPUTE, plume::RenderBufferBarrier(lamp_tiles_.get(), plume::RenderBufferAccess::READ | plume::RenderBufferAccess::WRITE));
    if (use_history) transition(Stage::COMPUTE, {{&read, Layout::SHADER_READ}});
    list->setPipeline(Pipeline(kVFused));
    list->setComputePushConstants(0, &push, 0, sizeof(push));
    list->dispatch(g.nx, g.ny, 1);
  } else {
    pass_timing_->Mark(list, "vol inject");
    if (use_history) transition(Stage::COMPUTE, {{&read, Layout::SHADER_READ}});
    transition(Stage::COMPUTE, {{&write, Layout::GENERAL}, {&accum_, Layout::GENERAL}});
    list->setComputeDescriptorSet(uav_sets_[parity_].set.get(), 3);
    list->setPipeline(Pipeline(kVInject));
    list->setComputePushConstants(0, &push, 0, sizeof(push));
    list->dispatch((g.nx + 7) / 8, (g.ny + 7) / 8, g.nz);

    // The separate integrate reads what the inject wrote.
    transition(Stage::COMPUTE, {{&write, Layout::SHADER_READ}});
    pass_timing_->Mark(list, "vol integrate");
    list->setComputeDescriptorSet(uav_sets_[2].set.get(), 3);
    list->setPipeline(Pipeline(kVIntegrate));
    list->setComputePushConstants(0, &push, 0, sizeof(push));
    list->dispatch((g.nx + 7) / 8, (g.ny + 7) / 8, 1);
  }

  // The composite (a pixel shader) reads the accumulated volume.
  transition(Stage::GRAPHICS, {{&accum_, Layout::SHADER_READ}});
  pass_timing_->Mark(list, "after vol integrate");
  return true;
}

// ---------------------------------------------------------------------------
// the second point: the end-of-scene copy of the main colour
// ---------------------------------------------------------------------------

bool Volumetrics::ColourSourceKey(const ResolveRecord& r, EdramKey* key) {
  if (r.flags & (kEventSurfaceUnreadable | kEventStackUnreadable)) {
    return false;
  }
  if ((r.resolve_flags & 7) != 0) {
    return false;  // colour 1..3 or depth: not the main colour (colour 0)
  }
  // As ResolveCache::Execute reads the source of a copy (and shafts.cpp ColourSourceKey): pitch and samples from the device's RB_SURFACE_INFO, base and
  // format from the bound surface's header (+0x1C), else the registers.
  const RegisterWindow pre(r.state.pre, guest::kEventWindowBegin, guest::kEventWindowBytes);
  const bool bound = pre.DeviceDword(guest::kDevColorSurfaces) != 0;
  xreg::RB_SURFACE_INFO surface_info;
  surface_info.value = pre.Register(guest::reg::kRbSurfaceInfo);
  key->pitch = uint16_t(surface_info.surface_pitch);
  key->samples = uint8_t(MsaaSampleCount(surface_info.msaa_samples));
  xreg::RB_COLOR_INFO color_info;
  color_info.value = bound ? LoadBe32(r.state.surfaces[0] + 0x1C) : pre.Register(guest::reg::kRbColorInfo);
  key->base_tiles = uint16_t(color_info.color_base | (color_info.color_base_bit_11 << 11));
  key->depth = 0;
  key->format = uint8_t(FoldColorFormat(uint32_t(color_info.color_format)));
  return true;
}

bool Volumetrics::BeforeResolve(const ResolveRecord& record, plume::RenderCommandList* list) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kVolumetrics);
  // Only after the first point of a frame whose volume was made, before the anchor draw, and until a copy of the main colour has come.
  if (!recorded_this_frame_ || copy_seen_ || !list || !ready_) {
    return false;
  }
  if (anchor_seen_ || composite_seen_) {
    return false;  // the scene is over: no copy of the main colour came in time
  }
  EdramKey key;
  const bool keyed = ColourSourceKey(record, &key);
  if (!keyed || !(key == pending_.colour) || (record.resolve_flags & 0x2000u) != 0) {
    return false;
  }
  copy_seen_ = true;
  return pending_.valid;  // an early composite only watches the copy
}

bool Volumetrics::Composite(plume::RenderCommandList* list, const AtmosphereShafts* shafts, bool& merged) {
  merged = false;
  if (!list || !pending_.valid || !edram_ || !passes_ || !pass_timing_) return false;
  pending_.valid = false;  // subsequent tiles read the composited colour
  const Pending& plan = pending_;
  if (shafts && view_ == 0 && shafts->colour == plan.colour &&
      shafts->width == plan.render[0] && shafts->height == plan.render[1] && shafts->samples == plan.host_samples) {
    merged = RecordComposite(list, plan, shafts);
  }
  composited_ = merged || RecordComposite(list, plan, nullptr);
  outcome_ = composited_ ? Outcome::kRecorded : Outcome::kNotRecorded;
  return composited_;
}

bool Volumetrics::RecordComposite(plume::RenderCommandList* list, const Pending& plan, const AtmosphereShafts* shafts) {
  EdramTargets::Target* colour = TargetOf(plan.colour, list);
  EdramTargets::Target* depth = TargetOf(plan.depth, list);
  if (!colour || !depth || colour->host_samples != plan.host_samples || depth->host_samples != plan.host_samples || !accum_.texture) {
    return false;
  }
  if (shafts && (!merged_layout_ || !apply_shaders_[2] || !apply_shaders_[3])) return false;
  plume::RenderPipeline* pipeline = Pipeline(ApplyVariant(colour->host_samples, shafts != nullptr));
  if (!pipeline) {
    return false;
  }
  uint32_t depth_slot = 0;
  uint32_t stencil_slot = 0;
  if (!edram_->SampleSlots(*depth, &depth_slot, &stencil_slot)) {
    return false;
  }
  // The depth plane is read as a texture; the colour is drawn into. After the pass the game's next draws bind their own layouts again.
  edram_->Transition(list, *depth, plume::RenderTextureLayout::SHADER_READ);
  edram_->Transition(list, *colour, plume::RenderTextureLayout::COLOR_WRITE);
  EdramTargets::Target* only[1] = {colour};
  plume::RenderFramebuffer* framebuffer = edram_->Framebuffer(only, 1, nullptr);
  if (!framebuffer) {
    return false;
  }
  const vol::GridDesc& g = plan.grid;
  MergedPush parameters{};
  ApplyPush& push = parameters.volume;
  push.slots[0] = depth_slot;
  push.slots[1] = accum_.slot;
  push.slots[2] = g.nx | (g.ny << 8) | (g.nz << 16) | (g.tiles_x << 24);
  push.slots[3] = vol::ApplyWord(plan.depth_sample, stable_, view_);
  push.sizes[0] = float(plan.render[0]);
  push.sizes[1] = float(plan.render[1]);
  push.sizes[2] = plan.extinction_scale;
  push.sizes[3] = plan.cap;
  push.depth[0] = g.near_m;
  push.depth[1] = plan.far_m;
  push.depth[2] = 1.0f / vol::LogRatio(g.near_m, plan.far_m);
  for (int i = 0; i < 4; ++i) {
    push.lin[i] = plan.lin[i];
  }
  if (shafts) {
    std::copy_n(shafts->tint, 3, parameters.shafts_tint);
    parameters.shafts_slot = shafts->slot;
    // CHECK: validate the combined layout and blend on both APIs with MSAA.
    pass_timing_->Mark(list, "atmosphere apply");
  } else {
    pass_timing_->Mark(list, "vol apply");
  }
  list->setFramebuffer(framebuffer);
  const plume::RenderViewport viewport{0.0f, 0.0f, float(plan.render[0]), float(plan.render[1])};
  list->setViewports(&viewport, 1);
  const plume::RenderRect scissor(0, 0, int32_t(plan.render[0]), int32_t(plan.render[1]));
  list->setScissors(&scissor, 1);
  passes_->Bind(list, shafts ? merged_layout_.get() : nullptr);
  list->setPipeline(pipeline);
  list->setGraphicsPushConstants(0, &parameters, 0, shafts ? sizeof(parameters) : sizeof(push));
  list->drawInstanced(3, 1, 0, 0);
  list->setFramebuffer(nullptr);
  pass_timing_->Mark(list, "after vol apply");
  if (capture_wanted_) {
    const unsigned ms = depth->host_samples > 1;
    auto& capture_pipeline = capture_pipelines_[ms];
    if (!capture_pipeline && apply_shaders_[ms]) {
      capture_pipeline = passes_->CreatePipeline(*apply_shaders_[ms], kVolumeFormat, "capture volume light");
    }
    if (capture_pipeline && passes_->EnsureImage(capture_, plan.render[0], plan.render[1], kVolumeFormat, "capture volume light")) {
      push.slots[3] = vol::ApplyWord(plan.depth_sample, stable_, 1);
      pass_timing_->Mark(list, "capture volume light");
      passes_->DrawInto(list, capture_, capture_pipeline.get(), &push, sizeof(push));
      pass_timing_->Mark(list, "after capture volume light");
      captured_ = true;
    }
  }
  ++runs_;
  return true;
}

// ---------------------------------------------------------------------------
// the frame
// ---------------------------------------------------------------------------

const char* Volumetrics::OutcomeName(Outcome outcome) {
  switch (outcome) {
    case Outcome::kNoTrigger: return "no resolve of the frame was the first point (the mid-scene depth copy)";
    case Outcome::kWorld: return "the world is outside the admitted volume views";
    case Outcome::kNoCamera: return "no previous frame's camera";
    case Outcome::kNoLight: return "no usable light constants in the main view's draws, or no inputs";
    case Outcome::kGated: return "nothing to show now (a medium too thin, no sun, no lamp, no headlight): nothing recorded";
    case Outcome::kTooSmall: return "the picture is smaller than the passes are worth";
    case Outcome::kNotRecorded: return "a pipeline, an image or a buffer could not be made (see the errors above)";
    case Outcome::kSkyOnly: return "the volume was made, no copy of the main colour came after it before the anchor draw: nothing composited";
    case Outcome::kRecorded: return "the volume made and composited";
  }
  return "?";
}

menu_world::World Volumetrics::FrameWorld() const {
  if (play_view_ == pause_view_) {
    return menu_world::World::kNone;  // no main view in the frame, or both kinds
  }
  return play_view_ ? menu_world::World::kPlay : menu_world::World::kNone;
}

std::string Volumetrics::LevelName() const { return std::string(vol::Name(level_)); }

void Volumetrics::EndFrame() {
  if (recorded_this_frame_) {
    const bool was_fallen_back = policy_.fallen_back();
    if (!temporal::IsPauseView(pending_.colour.samples)) policy_.EndOfFrame(anchor_, copy_seen_);
    if (!composited_) {
      ++lost_;
    }
    if (was_fallen_back != policy_.fallen_back()) {
      if (policy_.fallen_back()) {
        REXLOG_WARN("{} frame {}: no copy of the main colour came after the first point in {} frames in a row: the volume is composited at {} from now on, "
                    "before the fog; the copy is still watched",
                    kPrefix, frame_, shafts_anchor::Policy::kMissesToFallBack, shafts_anchor::AnchorName(shafts_anchor::Anchor::kMidScene));
      } else {
        REXLOG_INFO("{} frame {}: the copy of the main colour came again: the volume is composited at {} again", kPrefix, frame_,
                    shafts_anchor::AnchorName(shafts_anchor::Anchor::kEndOfScene));
      }
    }
  }
  if (recorded_this_frame_ && SkipsLightCones()) {
    // counted by the Scene's skip; nothing here
  }
}

void Volumetrics::OnPresent() {
  if (!gfx_preset::retain_scene_resources.load(std::memory_order_relaxed)) {
    for (auto& spare : spare_grids_) ReleaseSpareGrid(spare);
  }
  if (level_ != Level::kOff) {
    EndFrame();
  }
  if (census_every_ != 0 && (play_view_ || pause_view_)) {
    Census();
  }
  if (level_ == Level::kOff) {
    // Off for a second: the images go back (they are made again by the first volume after).
    if (!gfx_preset::retain_scene_resources.load(std::memory_order_relaxed) && off_frames_ < kReleaseAfterFrames && ++off_frames_ == kReleaseAfterFrames) {
      ReleaseResources();
    }
    unused_frames_ = 0;
  } else {
    off_frames_ = 0;
    // A noon or a menu gives no volume for long: the images go back after a while.
    if (recorded_this_frame_) {
      unused_frames_ = 0;
    } else if (!gfx_preset::retain_scene_resources.load(std::memory_order_relaxed) && unused_frames_ < kReleaseAfterFrames && ++unused_frames_ == kReleaseAfterFrames) {
      ReleaseResources();
    }
  }
  light_held_.Keep(light_votes_, LightScene(), GarageLit());  // before the frame's flags are forgotten
  light_votes_.Clear();
  anchor_seen_ = false;
  composite_seen_ = false;
  play_view_ = false;
  pause_view_ = false;
  first_point_seen_ = false;
  main_draws_ = 0;
  vs_view_inverse_draws_ = 0;
  draw_camera_.reset();
  draw_camera_reads_ = 0;
  draw_camera_samples_ = 0;
  draw_camera_confirmed_ = false;
  used_draw_camera_ = false;
  pending_ = Pending{};
  outcome_ = Outcome::kNoTrigger;
  recorded_this_frame_ = false;
  composited_ = false;
  copy_seen_ = false;
  ++frame_;
}

void Volumetrics::Census() {
  const bool periodic = census_frames_logged_ < 3 || frame_ % census_every_ == 0;
  if (!periodic) {
    return;
  }
  ++census_frames_logged_;
  const auto strength_index = history_frame_ == frame_ && history_.valid ? history_strength_index_ : CurrentStrengthIndex();
  REXLOG_INFO("{} frame {}: {} view, {} (level {}, strength {}); {} first points, {} gated, {} without a camera, {} lost, {} composites; collector: {} (atlas slot {}, "
              "age {} frames), fog quad: {}; history {}; camera this frame's in {} of {} volumes; sun {}; look: {}",
              kPrefix, frame_, pause_view_ ? "pause/map" : "play", OutcomeName(outcome_), vol::Name(level_), vol::kStrengthWords[strength_index], triggers_, gated_, skipped_no_camera_, lost_,
              runs_, collector_.valid ? std::format("{} draws", collector_.draws) : std::string("none"),
              collector_.valid && collector_.atlas_slot != vol::kNoSlot ? std::to_string(collector_.atlas_slot) : std::string("none"),
              collector_.valid ? frame_ - collector_.frame : 0, fog_seen_ ? std::format("colour ({:.3f}, {:.3f}, {:.3f}), opacity {:.2f}", fog_colour_[0], fog_colour_[1], fog_colour_[2], fog_colour_[3]) : std::string("not seen"),
              history_.valid ? "valid" : "none", current_camera_, volumes_,
              census_sun_valid_ ? std::format("toward ({:.3f}, {:.3f}, {:.3f}), elevation {:.1f} degrees, colour ({:.3f}, {:.3f}, {:.3f}), shadow fade {:.2f}", census_sun_[0],
                                              census_sun_[1], census_sun_[2], census_sun_[3], census_sun_colour_[0], census_sun_colour_[1], census_sun_colour_[2], census_sun_fade_)
                                : std::string("not read"),
              std::format("weathers clear {:.2f} fog {:.2f} rain {:.2f}, hours night {:.2f} low sun {:.2f} day {:.2f}; sigma {:.4f}, lamps x{:.2f}, headlights x{:.2f}, sun x{:.2f}, "
                          "g sun {:.2f} lamp {:.2f} head {:.2f}, dimming {:.2f}, cap {:.1f}",
                          look_weights_.clear, look_weights_.fog, look_weights_.rain, look_weights_.night, look_weights_.low, look_weights_.day, look_.sigma, look_.lamp_strength,
                          look_.head_strength, look_.sun_strength, look_.g_sun, look_.g_lamp, look_.g_head, look_.extinction, look_.cap));
  // Which rules ran (mcla_gpu_vol_stable), the history's weight of the last volume and the camera's smoothed move, the debug view
  REXLOG_INFO("{} frame {}: steady rules {}, history weight {:.3f} (camera move {:.3f}), camera moved on from the last two frames' in {} of {} volumes, debug view {}", kPrefix, frame_,
              stable_ ? "on" : "off (the first version)", last_weight_, motion_, extrapolated_camera_, volumes_, view_);
}

}  // namespace mcla::gpu
