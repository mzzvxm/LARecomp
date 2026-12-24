// MCLA GPU renderer -- volumetric clouds (ported from RealityFX RDR1). See clouds.h.

#include "clouds.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include <rex/logging/log_category.h>

#include "descriptors.h"
#include "device.h"
#include "draw_decode.h"
#include "draw_state.h"
#include "host_shaders.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "mc_engine/gameplay/time_of_day.h"
#include "pass_timing.h"
#include "scene_noise.h"
#include "upload.h"
#include "world_clock.h"

namespace mcla::gpu {
namespace {

constexpr const char* kPrefix = "[clouds]";
constexpr uint8_t kWriteRgb = uint8_t(plume::RenderColorWriteEnable::RED) |
                              uint8_t(plume::RenderColorWriteEnable::GREEN) |
                              uint8_t(plume::RenderColorWriteEnable::BLUE);
constexpr plume::RenderTextureFlags kStorageFlags =
    plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;

constexpr uint32_t kVsReflection = 43;
constexpr uint64_t kFogInFogPs = 0x0E5798C2CF01820Bull;
constexpr uint64_t kFogAboveFogPs = 0x51A47627B1B209BFull;
constexpr uint32_t kPsFogColour = 64;

constexpr float kCutStepMetres = 25.0f;
constexpr float kCutCosAngle = 0.76f;  // ~40 deg sudden turn

float BankFloat(const uint8_t* bank, uint32_t reg, uint32_t comp) {
  return std::bit_cast<float>(LoadBe32(bank + reg * 16 + comp * 4));
}

void ReadF3(const uint8_t* bank, uint32_t reg, float out[3]) {
  const float x = BankFloat(bank, reg, 0);
  const float y = BankFloat(bank, reg, 1);
  const float z = BankFloat(bank, reg, 2);
  if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
  }
}

float SafeFloat(float v, float fallback) {
  return std::isfinite(v) ? v : fallback;
}

bool Finite3(const float v[3]) {
  return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

// Per-shader PS register layout for MCLA's xSkyhat main-view pixel shaders (audited in Phase 0).
struct SkyRegMap {
  uint64_t ps_id;
  uint8_t sun_dir;
  uint8_t sun_col;
  uint8_t cloud_col;
  uint8_t sunset_col;
  uint8_t top_cloud_col;
  uint8_t cloud_thresh;
  uint8_t cloud_bias;
  uint8_t cloud_fade_out;
  uint8_t top_cloud_params;
  uint8_t cloud_thickness;
  uint8_t cloud_shadow;
  uint8_t inscatter;
  uint8_t hdr_exp;
  uint8_t hdr_sun_exp;
  uint8_t moon_pos;   // 0 if no moon
  uint8_t moon_col;
  uint8_t moon_vis;
  bool is_main_view;
};

constexpr SkyRegMap kSkyMaps[] = {
    // xSkyhat ps_main
    {0xC7D5174E04D352E4ull, 65, 66, 67, 68, 73, 69, 70, 71, 72, 76, 74, 75, 78, 79, 0, 0, 0, true},
    // xSkyhat ps_main_cheap
    {0x37BB7CE96694769Eull, 65, 66, 67, 68, 73, 69, 70, 71, 72, 75, 74, 0, 77, 78, 0, 0, 0, true},
    // xSkyhat ps_main_withmoon
    {0x45484886A2840899ull, 65, 66, 68, 69, 74, 70, 71, 72, 73, 77, 75, 76, 101, 102, 82, 81, 79, true},
    // xSkyhat ps_main_withstarfield
    {0xD3B9FE4A90C0EF08ull, 65, 66, 67, 68, 73, 69, 70, 71, 72, 76, 74, 75, 79, 80, 0, 0, 0, true},
    // xSkyhat ps_main_withstarfield_withmoon
    {0xCE703509D1285287ull, 65, 66, 68, 69, 74, 70, 71, 72, 73, 77, 75, 76, 102, 103, 83, 82, 80, true},
    // xSkyhat ps_dpenvmapsky (reflection env map sky)
    {0x1B0336CB63F48F9Eull, 65, 68, 71, 72, 77, 73, 74, 75, 76, 80, 78, 0, 82, 83, 0, 0, 0, false},
    // xSkyhat ps_miniSky
    {0xC68BEA0366BA9DE0ull, 65, 68, 71, 72, 77, 73, 74, 75, 76, 80, 78, 0, 82, 83, 0, 0, 0, false},
};

const SkyRegMap* FindSkyMap(uint64_t ps_id) {
  for (const SkyRegMap& m : kSkyMaps) {
    if (m.ps_id == ps_id) return &m;
  }
  return nullptr;
}

bool PoseSane(const temporal::Mat4& w) {
  if (!temporal::Finite(w)) return false;
  if (std::fabs(w.m[0][3]) > 1e-3 || std::fabs(w.m[1][3]) > 1e-3 ||
      std::fabs(w.m[2][3]) > 1e-3 || std::fabs(w.m[3][3] - 1.0) > 1e-3) {
    return false;
  }
  for (int r = 0; r < 3; ++r) {
    const double len = std::sqrt(w.m[r][0] * w.m[r][0] + w.m[r][1] * w.m[r][1] +
                                 w.m[r][2] * w.m[r][2]);
    if (!(len > 0.98 && len < 1.02)) return false;
  }
  return true;
}

uint32_t SampleBucket(uint32_t samples) {
  if (samples >= 8) return 3;
  if (samples >= 4) return 2;
  if (samples >= 2) return 1;
  return 0;
}

}  // namespace

VolumetricClouds::~VolumetricClouds() = default;

void VolumetricClouds::Initialize(Device& device, FrameRing& frames, BindlessHeap& heap,
                                  HostPasses& passes, EdramTargets& edram,
                                  PassTiming& pass_timing) {
  clouds::RegisterSettings();
  device_ = &device;
  frames_ = &frames;
  heap_ = &heap;
  passes_ = &passes;
  edram_ = &edram;
  pass_timing_ = &pass_timing;
  pipelines_failed_ = false;
}

void VolumetricClouds::Shutdown() {
  ReleaseTargets();
  noise_.Shutdown(heap_, frames_);
  for (auto& s : cb_set_) s.reset();
  for (auto& b : cb_) b.reset();
  for (auto& p : composite_pipelines_) p.reset();
  for (auto& s : composite_shaders_) s.reset();
  for (auto& p : env_composite_pipelines_) p.reset();
  for (auto& s : env_composite_shaders_) s.reset();
  for (auto& p : pbrsky_ps_pipelines_) p.reset();
  for (auto& s : pbrsky_ps_shaders_) s.reset();
  march_pipeline_.reset();
  resolve_pipeline_.reset();
  pano_pipeline_.reset();
  pbrsky_cs_pipeline_.reset();
  march_shader_.reset();
  resolve_shader_.reset();
  pano_shader_.reset();
  pbrsky_cs_shader_.reset();
  compute_layout_.reset();
  device_ = nullptr;
  frames_ = nullptr;
  heap_ = nullptr;
  passes_ = nullptr;
  edram_ = nullptr;
  pass_timing_ = nullptr;
  pipelines_failed_ = false;
  pano_ready_ = false;
  pbrsky_ready_ = false;
  hist_valid_ = false;
}

void VolumetricClouds::ReleaseTargets() {
  march_uav_.reset();
  for (auto& s : resolve_uav_) s.reset();
  for (auto& s : pano_uav_) s.reset();
  pbrsky_uav_.reset();
  auto drop = [&](HostImage& img) {
    if (img.slot != kInvalidBindlessSlot && heap_) {
      heap_->ReleaseTexture(img.slot, TextureDimension::k2D);
    }
    if (frames_) {
      if (img.framebuffer) frames_->Retire(std::move(img.framebuffer));
      if (img.view) frames_->Retire(std::move(img.view));
      if (img.texture) frames_->Retire(std::move(img.texture));
    }
    img = HostImage{};
  };
  drop(cur_tex_);
  drop(depth_tex_);
  drop(hist_[0]);
  drop(hist_[1]);
  drop(pano_[0]);
  drop(pano_[1]);
  drop(sky_lut_);
  drop(sky_delta_lut_);
  march_w_ = 0;
  march_h_ = 0;
  hist_valid_ = false;
  pano_ready_ = false;
  pbrsky_ready_ = false;
}

uint64_t VolumetricClouds::HeldBytes() const {
  uint64_t bytes = noise_.HeldBytes();
  auto add = [&](const HostImage& img, uint32_t bpp) {
    if (img.texture) bytes += uint64_t(img.width) * img.height * bpp;
  };
  add(cur_tex_, 8);
  add(depth_tex_, 8);
  add(hist_[0], 8);
  add(hist_[1], 8);
  add(pano_[0], 8);
  add(pano_[1], 8);
  add(sky_lut_, 8);
  add(sky_delta_lut_, 8);
  return bytes;
}

void VolumetricClouds::BeginFrame() {
  ++frame_;
  settings_ = clouds::ReadSettings();
  const bool clouds_on = (settings_.quality != clouds::Quality::kOff);
  active_this_frame_ = (clouds_on || settings_.pbr_sky_enable) && !pipelines_failed_;
  if (settings_.quality != last_quality_) {
    hist_valid_ = false;
    last_quality_ = settings_.quality;
  }
  if (settings_.pbr_sky_enable != last_pbr_sky_) {
    hist_valid_ = false;
    pano_ready_ = false;
    last_pbr_sky_ = settings_.pbr_sky_enable;
  }
  detail_offset_moved_ = false;
  vs_view_inverse_draws_ = 0;
  draw_camera_.reset();
  draw_camera_reads_ = 0;
  draw_camera_bank_ = 0;
  draw_camera_samples_ = 0;
  draw_camera_confirmed_ = false;
  env_composited_this_frame_ = false;
  sky_ps_id_ = 0;
  sky_vs_id_ = 0;
  pre_copy_color_only_draws_ = 0;
  pre_copy_fog_draws_ = 0;
  post_copy_fog_draws_ = 0;
  resolve_seen_this_frame_ = false;
  composited_this_frame_ = false;
  if (!clouds_on) {
    pano_ready_ = false;
  }
  if (!settings_.pbr_sky_enable) {
    pbrsky_ready_ = false;
  }

  const double now_ms = mc::cinematic::SceneClockNowMs(frame_);
  if (last_clock_ms_ > 0.0 && now_ms > last_clock_ms_) {
    last_dt_s_ = static_cast<float>(std::min((now_ms - last_clock_ms_) * 1e-3, 0.25));
  } else {
    last_dt_s_ = 1.0f / 60.0f;
  }
  last_clock_ms_ = now_ms;
}

void VolumetricClouds::NoteSkyDraw(const ConstantBanks::Banks& banks, uint64_t ps_identity) {
  const SkyRegMap* m = FindSkyMap(ps_identity);
  if (!m || !m->is_main_view) return;

  const uint8_t* vs = banks.vs.data();
  const uint8_t* ps = banks.ps.data();

  sky_ps_id_ = ps_identity;
  for (uint32_t r = 0; r < 5u; ++r) {
    for (uint32_t comp = 0; comp < 4u; ++comp) {
      raw_sky_moon_regs_[r][comp] = SafeFloat(BankFloat(ps, 79u + r, comp), 0.0f);
    }
  }

  float sun[3];
  ReadF3(ps, m->sun_dir, sun);
  const float len = std::sqrt(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);
  if (len > 1e-4f && Finite3(sun)) {
    sky_.sun_dir[0] = sun[0] / len;
    sky_.sun_dir[1] = sun[1] / len;
    sky_.sun_dir[2] = sun[2] / len;
  }

  ReadF3(ps, m->sun_col, sky_.sun_col);
  ReadF3(ps, m->cloud_col, sky_.cloud_col);
  ReadF3(ps, m->sunset_col, sky_.sunset_col);
  ReadF3(ps, m->top_cloud_col, sky_.top_cloud_col);
  sky_.cloud_threshold = SafeFloat(BankFloat(ps, m->cloud_thresh, 0), sky_.cloud_threshold);
  sky_.cloud_bias = SafeFloat(BankFloat(ps, m->cloud_bias, 0), sky_.cloud_bias);
  sky_.cloud_shadow_strength = SafeFloat(BankFloat(ps, m->cloud_shadow, 0), sky_.cloud_shadow_strength);
  sky_.inscattering_range = m->inscatter ? SafeFloat(BankFloat(ps, m->inscatter, 0), 1.0f) : 1.0f;
  sky_.hdr_exposure = std::max(SafeFloat(BankFloat(ps, m->hdr_exp, 0), 1.0f), 0.001f);
  sky_.hdr_sun_exposure = std::max(SafeFloat(BankFloat(ps, m->hdr_sun_exp, 0), 1.0f), 0.0f);

  if (m->moon_pos != 0) {
    float mp[3];
    ReadF3(ps, m->moon_pos, mp);
    const float mlen = std::sqrt(mp[0] * mp[0] + mp[1] * mp[1] + mp[2] * mp[2]);
    if (mlen > 1e-4f && Finite3(mp)) {
      sky_.moon_dir[0] = mp[0] / mlen;
      sky_.moon_dir[1] = mp[1] / mlen;
      sky_.moon_dir[2] = mp[2] / mlen;
    }
    ReadF3(ps, m->moon_col, sky_.moon_col);
    sky_.moon_vis = std::clamp(BankFloat(ps, m->moon_vis, 0), 0.0f, 1.0f);
  } else {
    // MCLA's main night sky uses xSkyhat ps_main_withstarfield (no moon uniform registers)
    // and draws the moon sprite separately. Synthesize opposite-sun lunar direction & visibility
    // so night clouds receive crisp RDR1-calibrated silver-blue moonlight and lunar rims.
    const float mx = -sky_.sun_dir[0];
    const float my = std::max(-sky_.sun_dir[1], 0.28f);
    const float mz = -sky_.sun_dir[2];
    const float mlen = std::sqrt(mx * mx + my * my + mz * mz);
    if (mlen > 1e-4f) {
      sky_.moon_dir[0] = mx / mlen;
      sky_.moon_dir[1] = my / mlen;
      sky_.moon_dir[2] = mz / mlen;
    }
    sky_.moon_col[0] = 2.2f;
    sky_.moon_col[1] = 2.5f;
    sky_.moon_col[2] = 3.0f;
    // Smoothly fade moonlight in as the sun drops below the horizon (0 at +0.05 -> 1 at -0.12)
    const float t = std::clamp((0.05f - sky_.sun_dir[1]) / 0.17f, 0.0f, 1.0f);
    sky_.moon_vis = t * t * (3.0f - 2.0f * t);
  }

  // VS sky gradient & engine wind offset (DetailOffset at VS c69)
  ReadF3(vs, 72, sky_.sky_zenith);
  ReadF3(vs, 75, sky_.sky_az_west);
  ReadF3(vs, 96, sky_.sky_az_east);
  sky_.az_height = std::max(BankFloat(vs, 97, 0), 0.05f);
  sky_.az_strength = std::max(BankFloat(vs, 65, 0), 0.0f);

  const float dx_off = BankFloat(vs, 69, 0);
  const float dz_off = BankFloat(vs, 69, 1);
  if (std::isfinite(dx_off) && std::isfinite(dz_off)) {
    if (have_prev_detail_offset_) {
      const float vx = dx_off - prev_detail_offset_[0];
      const float vz = dz_off - prev_detail_offset_[1];
      const float vlen = std::sqrt(vx * vx + vz * vz);
      if (vlen > 1e-6f && vlen < 0.5f) {
        // Smoothly track MCLA's live engine wind direction from DetailOffset drift
        engine_wind_[0] = engine_wind_[0] * 0.9f + (vx / vlen) * 0.1f;
        engine_wind_[1] = engine_wind_[1] * 0.9f + (vz / vlen) * 0.1f;
        detail_offset_moved_ = true;
      }
    }
    prev_detail_offset_[0] = dx_off;
    prev_detail_offset_[1] = dz_off;
    have_prev_detail_offset_ = true;
  }

  sky_.ever_seen = true;
}

void VolumetricClouds::OnMainDraw(const temporal::MainMatch& match,
                                  const ConstantBanks::Banks& banks, uint64_t vs_identity,
                                  uint64_t ps_identity, int32_t exp_bias) {
  if (!active_this_frame_) return;
  if (!resolve_seen_this_frame_ && match.color && !match.depth) {
    ++pre_copy_color_only_draws_;
  }
  if (match.depth && match.color && !draw_camera_confirmed_ && draw_camera_reads_ < 256u &&
      (draw_camera_reads_ == 0u || draw_camera_bank_ != banks.vs_version)) {
    ++draw_camera_reads_;
    draw_camera_bank_ = banks.vs_version;
    std::array<float, 64> vs_floats;
    for (uint32_t i = 0; i < 64u; ++i) {
      vs_floats[i] = BankFloat(banks.vs.data(), i / 4u, i % 4u);
    }
    if (const auto cand = volumetrics::ReadDrawCamera(vs_floats)) {
      draw_camera_confirmed_ = draw_camera_ && draw_camera_samples_ == match.samples &&
                               volumetrics::SameDrawCamera(*draw_camera_, *cand);
      draw_camera_ = cand;
      draw_camera_samples_ = match.samples;
    }
  }
  if (match.color && match.depth) {
    exp_bias_ = exp_bias;
    const uint8_t* vs = banks.vs.data();
    temporal::Mat4 candidate{};
    uint32_t raw[16];
    for (uint32_t i = 0; i < 16; ++i) {
      raw[i] = LoadBe32(vs + 12 * 16 + i * 4);
      candidate.m[i / 4][i % 4] = double(std::bit_cast<float>(raw[i]));
    }
    const double pos_len2 = candidate.m[3][0] * candidate.m[3][0] +
                            candidate.m[3][1] * candidate.m[3][1] +
                            candidate.m[3][2] * candidate.m[3][2];
    if (PoseSane(candidate) && pos_len2 > 1.0) {
      std::memcpy(vs_view_inverse_, raw, sizeof(raw));
      ++vs_view_inverse_draws_;
    }
  }
  if (FindSkyMap(ps_identity)) {
    sky_vs_id_ = vs_identity;
  }
  NoteSkyDraw(banks, ps_identity);
  OnFogDraw(banks, ps_identity);

  if (match.depth) {
    const float w = BankFloat(banks.vs.data(), kVsReflection, 0);
    if (std::isfinite(w) && w >= 0.0f && w <= 4.0f) {
      wetness_ = w;
    }
  }
}

void VolumetricClouds::OnFogDraw(const ConstantBanks::Banks& banks, uint64_t ps_identity) {
  if (!active_this_frame_) return;
  if (ps_identity != kFogInFogPs && ps_identity != kFogAboveFogPs) return;
  if (resolve_seen_this_frame_) {
    ++post_copy_fog_draws_;
  } else {
    ++pre_copy_fog_draws_;
  }
  const uint8_t* ps = banks.ps.data();
  for (int i = 0; i < 4; ++i) {
    const float v = BankFloat(ps, kPsFogColour, i);
    if (std::isfinite(v)) fog_col_[i] = v;
  }
  fog_seen_ = true;
}

void VolumetricClouds::OnAnchor(const ConstantBanks::Banks& banks) {
  if (!active_this_frame_) return;
  const uint8_t* ps = banks.ps.data();
  const float width = BankFloat(ps, 62, 0);
  const float height = BankFloat(ps, 62, 1);
  if (!(width >= 16.0f && width <= 16384.0f && height >= 16.0f && height <= 16384.0f)) {
    return;
  }
  temporal::Camera cam;
  if (temporal::ExtractCamera(ps, uint32_t(width + 0.5f), uint32_t(height + 0.5f), frame_, &cam) !=
      temporal::Reject::kNone) {
    return;
  }
  if (have_cam_) {
    cam_prev_ = cam_cur_;
    have_prev_cam_ = true;
  }
  cam_cur_ = cam;
  have_cam_ = true;
}

void VolumetricClouds::ComputeWeatherWeights(float out_w[6]) const {
  for (int i = 0; i < 6; ++i) out_w[i] = 0.0f;
  // Map MCLA's 4 engine weathers (0=Nice, 1=Cloudy, 2=Stormy, 3=Foggy) onto their
  // matching RDR1 shader slots: Nice->1(Fair), Cloudy->2(Cloudy), Stormy->4(Stormy), Foggy->5(Overcast).
  static constexpr int kMclaToShaderSlot[4] = {1, 2, 4, 5};
  if (!settings_.weather_auto) {
    const int idx = std::clamp(settings_.weather_preset, 0, 3);
    out_w[kMclaToShaderSlot[idx]] = 1.0f;
    return;
  }

  // Read live 4-weather blend weights from MCLA guest memory:
  //   0 = Nice, 1 = Cloudy, 2 = Stormy, 3 = Foggy
  float mw[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  if (Weather_GetWeights(mw)) {
    out_w[1] = mw[0];  // Nice
    out_w[2] = mw[1];  // Cloudy
    out_w[4] = mw[2];  // Stormy
    out_w[5] = mw[3];  // Foggy
    return;
  }

  // Fallback: estimate coverage from xSkyhat CloudThreshold & CloudBias
  const float est = 3.0f * std::clamp((0.55f * sky_.cloud_threshold - sky_.cloud_bias + 0.50f) * 1.15f, 0.0f, 1.0f);
  const int lo = std::clamp(int(std::floor(est)), 0, 3);
  const int hi = std::clamp(lo + 1, 0, 3);
  const float f = est - float(lo);
  out_w[kMclaToShaderSlot[lo]] += 1.0f - f;
  out_w[kMclaToShaderSlot[hi]] += f;
}

bool VolumetricClouds::EnsurePipelines(uint32_t host_samples) {
  if (pipelines_failed_ || !device_ || !passes_ || !heap_) return false;

  if (!compute_layout_) {
    cb_builder_.begin();
    cb_builder_.addByteAddressBuffer(0);  // t0, space 2: CloudGpuConstants
    cb_builder_.end();

    uav_builder_.begin();
    uav_builder_.addReadWriteTexture(0);  // u0, space 3: primary RGBA16F
    uav_builder_.addReadWriteTexture(1);  // u1, space 3: secondary RG16F
    uav_builder_.end();

    plume::RenderPipelineLayoutBuilder b;
    b.begin(/*isLocal=*/false, /*allowInputLayout=*/false);
    b.addDescriptorSet(heap_->texture_set_builder());  // set 0, space 0: Texture2D[]
    b.addDescriptorSet(heap_->texture_set_builder());  // set 1, space 1: Texture3D[]
    b.addDescriptorSet(heap_->sampler_set_builder());  // set 2, space 2: SamplerState[]
    b.addDescriptorSet(cb_builder_);                   // set 3, space 3: CloudGpuConstants
    b.addDescriptorSet(uav_builder_);                  // set 4, space 4: RWTexture2D u0/u1
    b.addPushConstant(0, 5, sizeof(ComputePush), plume::RenderShaderStageFlag::COMPUTE);
    b.end();
    compute_layout_ = device_->CreatePipelineLayout(b, "clouds compute layout");
    if (!compute_layout_) {
      REXLOG_ERROR("{} failed to create compute pipeline layout", kPrefix);
      pipelines_failed_ = true;
      return false;
    }

    auto make_cs = [&](HostShaderBlob blob, std::unique_ptr<plume::RenderShader>& sh,
                       std::unique_ptr<plume::RenderPipeline>& pipe, const char* label) {
      sh = device_->CreateShader(blob.data, blob.size, "main", blob.name);
      if (!sh) return false;
      plume::RenderComputePipelineDesc desc;
      desc.pipelineLayout = compute_layout_.get();
      desc.computeShader = sh.get();
      pipe = device_->CreateComputePipeline(desc, label);
      return pipe != nullptr;
    };

    if (!make_cs(CloudsMarchShader(), march_shader_, march_pipeline_, "clouds march") ||
        !make_cs(CloudsResolveShader(), resolve_shader_, resolve_pipeline_, "clouds resolve") ||
        !make_cs(CloudsPanoShader(), pano_shader_, pano_pipeline_, "clouds pano") ||
        !make_cs(CloudsPbrSkyComputeShader(), pbrsky_cs_shader_, pbrsky_cs_pipeline_, "clouds pbrsky lut")) {
      REXLOG_ERROR("{} failed to create compute pipelines", kPrefix);
      pipelines_failed_ = true;
      return false;
    }

    for (uint32_t i = 0; i < 2; ++i) {
      const HostShaderBlob blob = CloudsCompositeShader(i != 0);
      composite_shaders_[i] = passes_->CreateShader(blob.data, blob.size, blob.name);
      if (!composite_shaders_[i]) {
        REXLOG_ERROR("{} failed to create composite pixel shader {}", kPrefix, i);
        pipelines_failed_ = true;
        return false;
      }
      const HostShaderBlob env_blob = CloudsEnvCompositeShader(i != 0);
      env_composite_shaders_[i] = passes_->CreateShader(env_blob.data, env_blob.size, env_blob.name);
      if (!env_composite_shaders_[i]) {
        REXLOG_ERROR("{} failed to create env composite pixel shader {}", kPrefix, i);
        pipelines_failed_ = true;
        return false;
      }
      const HostShaderBlob pbr_blob = CloudsPbrSkyPixelShader(i != 0);
      pbrsky_ps_shaders_[i] = passes_->CreateShader(pbr_blob.data, pbr_blob.size, pbr_blob.name);
      if (!pbrsky_ps_shaders_[i]) {
        REXLOG_ERROR("{} failed to create pbrsky pixel shader {}", kPrefix, i);
        pipelines_failed_ = true;
        return false;
      }
    }
  }

  const uint32_t bucket = SampleBucket(host_samples);
  if (!composite_pipelines_[bucket]) {
    plume::RenderBlendDesc blend = {};
    blend.blendEnabled = true;
    blend.srcBlend = plume::RenderBlend::ONE;
    blend.dstBlend = plume::RenderBlend::SRC_ALPHA;
    blend.blendOp = plume::RenderBlendOperation::ADD;
    blend.srcBlendAlpha = plume::RenderBlend::ZERO;
    blend.dstBlendAlpha = plume::RenderBlend::ONE;
    blend.blendOpAlpha = plume::RenderBlendOperation::ADD;
    blend.renderTargetWriteMask = kWriteRgb;

    const bool ms = host_samples > 1;
    composite_pipelines_[bucket] = passes_->CreatePipeline(
        passes_->layout(), *composite_shaders_[ms ? 1 : 0],
        plume::RenderFormat::R16G16B16A16_FLOAT, blend, host_samples, "clouds composite");
    if (!composite_pipelines_[bucket]) {
      REXLOG_ERROR("{} failed to create composite pipeline ({}x)", kPrefix, host_samples);
      pipelines_failed_ = true;
      return false;
    }
  }

  if (!pbrsky_ps_pipelines_[bucket]) {
    // Multiplicative tint blend: dst.rgb = dst.rgb * src.rgb (never blows out MCLA's HDR sky).
    plume::RenderBlendDesc mul_blend = {};
    mul_blend.blendEnabled = true;
    mul_blend.srcBlend = plume::RenderBlend::ZERO;
    mul_blend.dstBlend = plume::RenderBlend::SRC_COLOR;
    mul_blend.blendOp = plume::RenderBlendOperation::ADD;
    mul_blend.srcBlendAlpha = plume::RenderBlend::ZERO;
    mul_blend.dstBlendAlpha = plume::RenderBlend::ONE;
    mul_blend.blendOpAlpha = plume::RenderBlendOperation::ADD;
    mul_blend.renderTargetWriteMask = kWriteRgb;

    const bool ms = host_samples > 1;
    pbrsky_ps_pipelines_[bucket] = passes_->CreatePipeline(
        passes_->layout(), *pbrsky_ps_shaders_[ms ? 1 : 0],
        plume::RenderFormat::R16G16B16A16_FLOAT, mul_blend, host_samples, "clouds pbrsky composite");
    if (!pbrsky_ps_pipelines_[bucket]) {
      REXLOG_ERROR("{} failed to create pbrsky composite pipeline ({}x)", kPrefix, host_samples);
      pipelines_failed_ = true;
      return false;
    }
  }

  return true;
}

bool VolumetricClouds::EnsureBuffers(uint32_t frame_slot) {
  if (frame_slot >= kFramesInFlight) return false;
  if (cb_[frame_slot] && cb_set_[frame_slot]) return true;

  const uint64_t size = sizeof(clouds::CloudGpuConstants);
  cb_[frame_slot] = device_->CreateBuffer(
      plume::RenderBufferDesc::UploadBuffer(size, plume::RenderBufferFlag::STORAGE),
      "clouds constants");
  if (!cb_[frame_slot]) return false;

  cb_set_[frame_slot] = device_->CreateDescriptorSet(cb_builder_, 1, 0, "clouds constants set");
  if (!cb_set_[frame_slot]) {
    cb_[frame_slot].reset();
    return false;
  }
  cb_set_[frame_slot]->setBuffer(0, cb_[frame_slot].get(), size);
  return true;
}

bool VolumetricClouds::EnsureTargets(uint32_t march_w, uint32_t march_h, bool want_pano,
                                     bool want_clouds, bool want_pbr) {
  auto make_img = [&](HostImage& img, uint32_t w, uint32_t h, plume::RenderFormat fmt,
                      const char* name) -> bool {
    return passes_->EnsureImage(img, w, h, fmt, name, kStorageFlags, 1);
  };

  if (want_clouds && (march_w_ != march_w || march_h_ != march_h || !cur_tex_.texture)) {
    ReleaseTargets();

    if (!make_img(cur_tex_, march_w, march_h, plume::RenderFormat::R16G16B16A16_FLOAT, "clouds cur") ||
        !make_img(depth_tex_, march_w, march_h, plume::RenderFormat::R32G32_FLOAT, "clouds depth") ||
        !make_img(hist_[0], march_w, march_h, plume::RenderFormat::R16G16B16A16_FLOAT, "clouds hist 0") ||
        !make_img(hist_[1], march_w, march_h, plume::RenderFormat::R16G16B16A16_FLOAT, "clouds hist 1")) {
      ReleaseTargets();
      return false;
    }

    march_uav_ = device_->CreateDescriptorSet(uav_builder_, 2, 0, "clouds march uav");
    if (!march_uav_) {
      ReleaseTargets();
      return false;
    }
    march_uav_->setTexture(0, cur_tex_.texture.get(), plume::RenderTextureLayout::GENERAL, cur_tex_.view.get());
    march_uav_->setTexture(1, depth_tex_.texture.get(), plume::RenderTextureLayout::GENERAL, depth_tex_.view.get());

    for (uint32_t p = 0; p < 2; ++p) {
      resolve_uav_[p] = device_->CreateDescriptorSet(uav_builder_, 2, 0, "clouds resolve uav");
      if (!resolve_uav_[p]) {
        ReleaseTargets();
        return false;
      }
      resolve_uav_[p]->setTexture(0, hist_[p].texture.get(), plume::RenderTextureLayout::GENERAL, hist_[p].view.get());
      resolve_uav_[p]->setTexture(1, depth_tex_.texture.get(), plume::RenderTextureLayout::GENERAL, depth_tex_.view.get());
    }

    march_w_ = march_w;
    march_h_ = march_h;
    hist_valid_ = false;
  }

  if (want_clouds && want_pano && !pano_[0].texture) {
    for (uint32_t p = 0; p < 2; ++p) {
      if (!passes_->EnsureImage(pano_[p], kPanoWidth, kPanoHeight,
                                plume::RenderFormat::R16G16B16A16_FLOAT, "clouds pano",
                                kStorageFlags, 1)) {
        return false;
      }
      pano_uav_[p] = device_->CreateDescriptorSet(uav_builder_, 2, 0, "clouds pano uav");
      if (!pano_uav_[p]) return false;
      pano_uav_[p]->setTexture(0, pano_[p].texture.get(), plume::RenderTextureLayout::GENERAL, pano_[p].view.get());
      pano_uav_[p]->setTexture(1, depth_tex_.texture.get(), plume::RenderTextureLayout::GENERAL, depth_tex_.view.get());
    }
    pano_ready_ = false;
  }

  if (want_pbr && !sky_lut_.texture) {
    if (!make_img(sky_lut_, kSkyLutWidth, kSkyLutHeight,
                  plume::RenderFormat::R16G16B16A16_FLOAT, "clouds pbrsky lut") ||
        !make_img(sky_delta_lut_, kSkyLutWidth, kSkyLutHeight,
                  plume::RenderFormat::R16G16B16A16_FLOAT, "clouds pbrsky delta lut")) {
      return false;
    }
    pbrsky_uav_ = device_->CreateDescriptorSet(uav_builder_, 2, 0, "clouds pbrsky uav");
    if (!pbrsky_uav_) return false;
    pbrsky_uav_->setTexture(0, sky_lut_.texture.get(), plume::RenderTextureLayout::GENERAL, sky_lut_.view.get());
    pbrsky_uav_->setTexture(1, sky_delta_lut_.texture.get(), plume::RenderTextureLayout::GENERAL, sky_delta_lut_.view.get());
    pbrsky_ready_ = false;
  }

  return true;
}

bool VolumetricClouds::IsMainSkyDraw(uint64_t ps_identity) const {
  const SkyRegMap* m = FindSkyMap(ps_identity);
  return m && m->is_main_view;
}

bool VolumetricClouds::IsSkyFamilyDraw(uint64_t ps_identity) const {
  if (IsMainSkyDraw(ps_identity)) return true;
  // xSkyhat ps_sunonly (0x347BAEE87E5AE632) and xGroundHat (0x5F6C293FBD9AE1B8)
  return ps_identity == 0x347BAEE87E5AE632ull || ps_identity == 0x5F6C293FBD9AE1B8ull || ps_identity == 0ull;
}

bool VolumetricClouds::OnAfterMainSky(plume::RenderCommandList* list, EdramTargets::Target* colour_target,
                                      EdramTargets::Target* depth_target, uint32_t depth_samples,
                                      uint32_t frame_slot, UploadRing& upload) {
  if (!active_this_frame_ || composited_this_frame_ || !list || !edram_ || !heap_ || !passes_ || !pass_timing_) {
    return false;
  }
  if (!have_cam_ || !sky_.ever_seen || !colour_target || !depth_target || !colour_target->texture ||
      !depth_target->texture) {
    return false;
  }
  if (!RenderAndComposite(list, colour_target, depth_target, depth_samples, frame_slot, upload)) {
    return false;
  }
  composited_this_frame_ = true;
  return true;
}

bool VolumetricClouds::OnResolve(const ResolveRecord& record, const ResolveCache::Summary& summary,
                                 plume::RenderCommandList* list, uint32_t frame_slot,
                                 UploadRing& upload) {
  if (!active_this_frame_ || !list || !edram_ || !heap_ || !passes_ || !pass_timing_) return false;
  if ((record.flags & kEventInsideEndTiling) || summary.clears_depth ||
      summary.dest_address != kTriggerDestination || !summary.source || !have_cam_) {
    return false;
  }
  if (!sky_.ever_seen) return false;
  resolve_seen_this_frame_ = true;
  if (composited_this_frame_) {
    return false;
  }

  // Locate the main HDR colour target & depth target matching this mid-scene depth copy
  EdramKey colour_key{};
  colour_key.base_tiles = temporal::kMainColorBase;
  colour_key.pitch = temporal::kMainPitch;
  colour_key.depth = 0;
  colour_key.format = uint8_t(xe::ColorRenderTargetFormat::k_2_10_10_10_FLOAT);
  colour_key.samples = summary.source_key.samples;

  auto get_target = [&](const EdramKey& key) -> EdramTargets::Target* {
    const EdramTargets::Target* found = edram_->Find(key);
    if (!found || !found->texture) return nullptr;
    bool unset = false;
    return edram_->Get(key, found->height, found->scale, 0, list, &unset);
  };

  EdramTargets::Target* colour_target = get_target(colour_key);
  EdramTargets::Target* depth_target = get_target(summary.source_key);
  if (!RenderAndComposite(list, colour_target, depth_target, summary.source_key.samples, frame_slot, upload)) {
    return false;
  }
  composited_this_frame_ = true;
  return true;
}

bool VolumetricClouds::RenderAndComposite(plume::RenderCommandList* list, EdramTargets::Target* colour_target,
                                          EdramTargets::Target* depth_target, uint32_t depth_samples,
                                          uint32_t frame_slot, UploadRing& upload) {
  if (!colour_target || !depth_target || !colour_target->texture || !depth_target->texture) return false;

  // Classify current 3D view (game, pause/photo, garage, overhead map): skip indoor garage.
  const bool is_pause_view = temporal::IsPauseView(depth_samples);
  const menu_world::World world =
      menu_world::Classify(is_pause_view, menu_world::LensOf(&cam_cur_), menu_world::GarageLighting());
  if (world == menu_world::World::kGarage) {
    return false;
  }

  uint32_t depth_slot = 0;
  uint32_t stencil_slot = 0;
  if (!edram_->SampleSlots(*depth_target, &depth_slot, &stencil_slot)) return false;

  EdramTargets::Target* only[1] = {colour_target};
  plume::RenderFramebuffer* framebuffer = edram_->Framebuffer(only, 1, nullptr);
  if (!framebuffer) return false;

  // Host-scaled picture dimensions (EdramTargets::Target::width/height are guest pixels;
  // the actual host texture is scale.Edge(width) x scale.Edge(height)).
  const uint32_t pic_w = (cam_cur_.width >= 64 && cam_cur_.width <= colour_target->width)
                             ? cam_cur_.width
                             : colour_target->width;
  const uint32_t pic_h = (cam_cur_.height >= 64 && cam_cur_.height <= colour_target->height)
                             ? cam_cur_.height
                             : colour_target->height;
  const uint32_t render_w = colour_target->scale.Edge(pic_w);
  const uint32_t render_h = colour_target->scale.Edge(pic_h);
  if (render_w < 64 || render_h < 64) return false;

  const bool clouds_on = (settings_.quality != clouds::Quality::kOff);
  const bool pbr_on = settings_.pbr_sky_enable;
  const uint32_t div = (settings_.quality == clouds::Quality::kQuarter) ? 4u
                       : (settings_.quality == clouds::Quality::kHalf)  ? 2u
                                                                        : 1u;
  const uint32_t march_w = std::max(render_w / div, 64u);
  const uint32_t march_h = std::max(render_h / div, 36u);
  const bool want_pano = clouds_on && (settings_.reflections || settings_.sun_occlusion > 0.01f);

  if (clouds_on && !noise_.EnsureUploaded(*device_, *frames_, *heap_, upload, frame_slot, list)) return false;
  if (!EnsurePipelines(colour_target->host_samples)) return false;
  if (!EnsureBuffers(frame_slot)) return false;
  if (!EnsureTargets(march_w, march_h, want_pano, clouds_on, pbr_on)) return false;

  // Use THIS frame's exact verified world DrawCamera (VS c0-c15 corroborated across two world draws;
  // never xSkyhat whose camera-centered skydome gWorld skews DeriveCamera).
  double live_pos[3] = {cam_cur_.position[0], cam_cur_.position[1], cam_cur_.position[2]};
  double live_right[3] = {cam_cur_.right[0], cam_cur_.right[1], cam_cur_.right[2]};
  double live_up[3] = {cam_cur_.up[0], cam_cur_.up[1], cam_cur_.up[2]};
  double live_fwd[3] = {cam_cur_.forward[0], cam_cur_.forward[1], cam_cur_.forward[2]};
  temporal::Mat4 live_proj = cam_cur_.projection;
  temporal::Mat4 cur_vp = cam_cur_.view_projection;
  bool used_vs_pose = false;
  if (draw_camera_ && draw_camera_confirmed_ &&
      draw_camera_samples_ == depth_samples) {
    temporal::Mat4 vs_view{};
    if (temporal::Inverse(draw_camera_->view_inverse, &vs_view)) {
      for (int i = 0; i < 3; ++i) {
        live_right[i] = draw_camera_->volume.right[i];
        live_up[i] = draw_camera_->volume.up[i];
        live_fwd[i] = draw_camera_->volume.forward[i];
        live_pos[i] = draw_camera_->volume.pos[i];
      }
      // Preserve MCLA's oblique frustum shift (m[2][0], m[2][1]) used for high-speed camera shake!
      // CloudRayFromUV reads it from pbr_sky3[2..3] so marching and reprojection stay exact inverses.
      live_proj = draw_camera_->projection;
      if (std::fabs(live_proj.m[2][0]) > 0.25 || !std::isfinite(live_proj.m[2][0])) live_proj.m[2][0] = 0.0;
      if (std::fabs(live_proj.m[2][1]) > 0.25 || !std::isfinite(live_proj.m[2][1])) live_proj.m[2][1] = 0.0;
      cur_vp = temporal::Mul(vs_view, live_proj);
      used_vs_pose = true;
    }
  }
  if (!used_vs_pose && vs_view_inverse_draws_ != 0) {
    temporal::Mat4 vs_world{};
    for (int r = 0; r < 4; ++r) {
      for (int col = 0; col < 4; ++col) {
        vs_world.m[r][col] = double(std::bit_cast<float>(vs_view_inverse_[r * 4 + col]));
      }
    }
    temporal::Mat4 vs_view{};
    if (PoseSane(vs_world) && temporal::Inverse(vs_world, &vs_view)) {
      for (int i = 0; i < 3; ++i) {
        live_right[i] = vs_world.m[0][i];
        live_up[i] = vs_world.m[1][i];
        live_fwd[i] = -vs_world.m[2][i];
        live_pos[i] = vs_world.m[3][i];
      }
      cur_vp = temporal::Mul(vs_view, live_proj);
      used_vs_pose = true;
    }
  }

  // Detect camera cut/teleport, view-kind switch, or manual time-of-day jump for history reset.
  const uint32_t hour_jumps = world_clock::HourJumps();
  const bool tod_jumped = (hour_jumps != last_hour_jumps_);
  last_hour_jumps_ = hour_jumps;
  if (tod_jumped) {
    pano_ready_ = false;
  }

  bool reset_hist = !hist_valid_ || !have_prev_vp_ || tod_jumped || (world != last_world_);
  last_world_ = world;
  if (!reset_hist && have_prev_cam_) {
    const float dx = float(live_pos[0] - cam_prev_.position[0]);
    const float dy = float(live_pos[1] - cam_prev_.position[1]);
    const float dz = float(live_pos[2] - cam_prev_.position[2]);
    if (dx * dx + dy * dy + dz * dz > kCutStepMetres * kCutStepMetres) {
      reset_hist = true;
    }
    const float dot_fwd = float(live_fwd[0] * cam_prev_.forward[0] +
                                live_fwd[1] * cam_prev_.forward[1] +
                                live_fwd[2] * cam_prev_.forward[2]);
    if (dot_fwd < kCutCosAngle) {
      reset_hist = true;
    }
  }

  float target_w[6];
  ComputeWeatherWeights(target_w);

  // Sync cloud motion & evolution with MCLA's own game clock (world_clock::Hour(), ~120 real sec / game hour
  // at stock midday rate, identical to RDR1). Freezes automatically when paused or on TOD jumps,
  // and scales naturally with slow-motion (Zone) and time_of_day_speed!
  // If time_of_day_hold is active during live play (dt_h == 0 while DetailOffset still drifts), fall back to last_dt_s_.
  float motion_dt = 0.0f;
  const float cur_hour = world_clock::Hour();
  if (cur_hour >= 0.0f && cur_hour < 24.0f) {
    if (prev_world_hour_ >= 0.0f && !tod_jumped) {
      const float dt_h = world_clock::HourStep(prev_world_hour_, cur_hour);
      if (dt_h > 1e-7f && dt_h < 0.1f) {
        motion_dt = std::min(dt_h * 120.0f, 0.25f);
      } else if (std::fabs(dt_h) <= 1e-7f && world == menu_world::World::kPlay && detail_offset_moved_) {
        motion_dt = last_dt_s_;
      }
    }
    prev_world_hour_ = cur_hour;
  } else if (world == menu_world::World::kPlay) {
    motion_dt = last_dt_s_;
  }
  cloud_time_s_ += motion_dt;

  // Smoothly blend weather preset weights (~2.0 s time constant) so both natural engine
  // weather transitions and manual F4 weather changes morph clouds smoothly without popping.
  float w[6];
  if (!have_smooth_weather_ || tod_jumped) {
    for (int i = 0; i < 6; ++i) smooth_weather_w_[i] = target_w[i];
    have_smooth_weather_ = true;
  } else {
    const float blend_dt = (motion_dt > 0.0f) ? motion_dt : last_dt_s_;
    const float alpha = 1.0f - std::exp(-blend_dt * 0.5f);
    float sum = 0.0f;
    for (int i = 0; i < 6; ++i) {
      smooth_weather_w_[i] += (target_w[i] - smooth_weather_w_[i]) * alpha;
      sum += smooth_weather_w_[i];
    }
    if (sum > 1e-5f) {
      for (int i = 0; i < 6; ++i) smooth_weather_w_[i] /= sum;
    }
  }
  for (int i = 0; i < 6; ++i) w[i] = smooth_weather_w_[i];

  // Integrate continuous cloud wind drift and evolution phase (matches rdr1_cloud_snapshot + rdr1_cloud_weather)
  static constexpr int kShaderSlotToMcla[6] = {0, 0, 1, 2, 2, 3};
  float weighted_wind = 0.0f;
  float weighted_evo = 0.0f;
  for (int i = 0; i < 6; ++i) {
    const auto& p = settings_.presets[kShaderSlotToMcla[i]];
    weighted_wind += w[i] * p.wind_speed;
    weighted_evo += w[i] * p.wind_evo;
  }
  const float ctrl_x = std::clamp(weighted_wind, 0.0f, 500.0f) * std::max(settings_.wind_speed, 0.0f) * 0.001f;
  const float ctrl_y = std::max(weighted_evo * settings_.evolution, 0.0f);
  const float wlen = std::sqrt(engine_wind_[0] * engine_wind_[0] + engine_wind_[1] * engine_wind_[1]);
  const float wx = (wlen > 1e-4f) ? (engine_wind_[0] / wlen) : 0.819232f;
  const float wz = (wlen > 1e-4f) ? (engine_wind_[1] / wlen) : 0.573462f;
  // 1.220656 = length(1.0, 0.7) prevailing upper-altitude drift scale from rdr1_cloud_snapshot
  cloud_motion_[0] += motion_dt * ctrl_x * (wx * 1.220656f);
  cloud_motion_[1] += motion_dt * ctrl_x * (wz * 1.220656f);
  cloud_motion_[2] += motion_dt * ctrl_x * ctrl_y;

  const float exp_factor = std::ldexp(1.0f, std::clamp(exp_bias_, -8, 12));
  const float tan_x = float(1.0 / std::max(std::fabs(live_proj.m[0][0]), 1e-6));
  const float tan_y = float(1.0 / std::max(std::fabs(live_proj.m[1][1]), 1e-6));

  // Pack CloudGpuConstants
  clouds::CloudGpuConstants c{};
  c.cam_pos[0] = float(live_pos[0]);
  c.cam_pos[1] = float(live_pos[1]);
  c.cam_pos[2] = float(live_pos[2]);
  c.cam_pos[3] = cloud_motion_[2];

  c.cam_right[0] = float(live_right[0]);
  c.cam_right[1] = float(live_right[1]);
  c.cam_right[2] = float(live_right[2]);
  c.cam_right[3] = tan_x;

  c.cam_up[0] = float(live_up[0]);
  c.cam_up[1] = float(live_up[1]);
  c.cam_up[2] = float(live_up[2]);
  c.cam_up[3] = tan_y;

  c.cam_fwd[0] = float(live_fwd[0]);
  c.cam_fwd[1] = float(live_fwd[1]);
  c.cam_fwd[2] = float(live_fwd[2]);
  c.cam_fwd[3] = cloud_time_s_;

  // Build camera-relative prev_vp in double precision so clouds_resolve_cs projects (ray * dist)
  // directly with zero float32 cancellation even at 1e6 m sky distances.
  const temporal::Mat4& prev_vp = have_prev_vp_ ? prev_vp_ : cur_vp;
  for (int r = 0; r < 3; ++r) {
    for (int col = 0; col < 4; ++col) {
      c.prev_vp[r][col] = float(prev_vp.m[r][col]);
    }
  }
  for (int col = 0; col < 4; ++col) {
    const double t = live_pos[0] * prev_vp.m[0][col] +
                     live_pos[1] * prev_vp.m[1][col] +
                     live_pos[2] * prev_vp.m[2][col] +
                     prev_vp.m[3][col];
    c.prev_vp[3][col] = float(t);
  }
  prev_vp_ = cur_vp;
  have_prev_vp_ = true;

  for (int i = 0; i < 3; ++i) {
    c.sun_dir[i] = sky_.sun_dir[i];
    c.sun_col[i] = sky_.sun_col[i];
    c.moon_dir[i] = sky_.moon_dir[i];
    c.moon_col[i] = sky_.moon_col[i];
    c.sky_zenith[i] = sky_.sky_zenith[i];
    c.sky_az_west[i] = sky_.sky_az_west[i];
    c.sky_az_east[i] = sky_.sky_az_east[i];
    c.cloud_col[i] = sky_.cloud_col[i];
    c.sunset_col[i] = sky_.sunset_col[i];
    c.top_cloud_col[i] = sky_.top_cloud_col[i];
    c.fog_col[i] = fog_seen_ ? fog_col_[i] : sky_.sky_az_west[i];
  }
  c.sun_dir[3] = sky_.hdr_exposure;
  c.sun_col[3] = sky_.hdr_sun_exposure;
  c.moon_dir[3] = sky_.moon_vis;
  c.moon_col[3] = wetness_;
  c.sky_zenith[3] = sky_.az_height;
  c.sky_az_west[3] = sky_.az_strength;
  c.sky_az_east[3] = sky_.inscattering_range;
  c.cloud_col[3] = sky_.cloud_threshold;
  c.sunset_col[3] = sky_.cloud_bias;
  c.top_cloud_col[3] = sky_.cloud_shadow_strength;
  // Pass MCLA's host target 2^exp_bias factor in fog_col[3] and live fog opacity in noise_slots1[3].
  c.fog_col[3] = exp_factor;

  c.weather_w0[0] = w[0];
  c.weather_w0[1] = w[1];
  c.weather_w0[2] = w[2];
  c.weather_w0[3] = w[3];
  c.weather_w1[0] = w[4];
  c.weather_w1[1] = w[5];
  c.weather_w1[2] = cloud_motion_[0];
  c.weather_w1[3] = cloud_motion_[1];

  c.shape_params[0] = settings_.coverage;
  c.shape_params[1] = settings_.density;
  c.shape_params[2] = 0.0f;
  c.shape_params[3] = 0.0f;

  c.detail_params[0] = settings_.detail;
  c.detail_params[1] = settings_.wind_speed;
  c.detail_params[2] = settings_.evolution;
  c.detail_params[3] = float(settings_.march_steps);

  c.light_params[0] = settings_.sun_intensity;
  c.light_params[1] = settings_.ambient_intensity;
  c.light_params[2] = settings_.silver_lining;
  c.light_params[3] = settings_.fog_blend;

  const CloudNoiseSlots& ns = noise_.slots();
  c.noise_slots0[0] = ns.noise_2d;
  c.noise_slots0[1] = ns.curl_2d;
  c.noise_slots0[2] = ns.cloud_types_2d;
  c.noise_slots0[3] = ns.worley_bubbly;
  c.noise_slots1[0] = ns.worley_swirley;
  c.noise_slots1[1] = ns.worley_noise;
  c.noise_slots1[2] = 0u;
  c.noise_slots1[3] = std::bit_cast<uint32_t>(
      fog_seen_ ? std::clamp(fog_col_[3], 0.0f, 1.0f) : 0.0f);

  for (int i = 0; i < 6; ++i) {
    const auto& p = settings_.presets[kShaderSlotToMcla[i]];
    auto& dst = c.weather_presets[i];
    dst.v0[0] = p.l0_cov_min;
    dst.v0[1] = p.l0_cov_max;
    dst.v0[2] = p.l0_alt;
    dst.v0[3] = p.l0_thickness;
    dst.v1[0] = p.l0_ext;
    dst.v1[1] = p.l1_cov_min;
    dst.v1[2] = p.l1_cov_max;
    dst.v1[3] = p.l1_alt;
    dst.v2[0] = p.l1_thickness;
    dst.v2[1] = p.l1_ext;
    dst.v2[2] = p.sun_mul;
    dst.v2[3] = p.sky_mul;
    dst.v3[0] = p.amb_mul;
    dst.v3[1] = p.lum_mul;
    dst.v3[2] = p.wind_speed;
    dst.v3[3] = p.wind_evo;
    dst.v4[0] = p.saturation;
    dst.v4[1] = p.aerial_perspective;
    dst.v4[2] = p.l0_stratus;
    dst.v4[3] = p.height_offset;
  }

  const bool pbr_lut_valid = pbr_on && sky_lut_.texture && sky_delta_lut_.texture && pbrsky_uav_ &&
                             sky_lut_.slot != kInvalidBindlessSlot;
  c.pbr_sky0[0] = pbr_lut_valid ? 1.0f : 0.0f;
  c.pbr_sky0[1] = settings_.pbr_sky_strength;
  c.pbr_sky0[2] = settings_.pbr_sky_palette;
  c.pbr_sky0[3] = settings_.pbr_sky_turbidity;
  c.pbr_sky1[0] = settings_.pbr_sky_rayleigh;
  c.pbr_sky1[1] = settings_.pbr_sky_ozone;
  c.pbr_sky1[2] = settings_.pbr_sky_multiscatter;
  c.pbr_sky1[3] = settings_.pbr_sky_sun_glow;
  c.pbr_sky2[0] = 0.0f;
  c.pbr_sky2[1] = float(settings_.pbr_sky_steps);
  c.pbr_sky2[2] = float(settings_.pbr_sky_debug);
  c.pbr_sky2[3] = std::bit_cast<float>(pbr_lut_valid ? sky_lut_.slot : kInvalidBindlessSlot);
  c.pbr_sky3[0] = settings_.pbr_sky_exposure;
  c.pbr_sky3[1] = settings_.pbr_sky_blue_depth;
  c.pbr_sky3[2] = float(live_proj.m[2][0]);
  c.pbr_sky3[3] = float(live_proj.m[2][1]);

  void* mapped = cb_[frame_slot]->map();
  if (!mapped) return false;
  std::memcpy(mapped, &c, sizeof(c));
  cb_[frame_slot]->unmap();

  using Layout = plume::RenderTextureLayout;
  namespace Stage = plume::RenderBarrierStage;
  auto transition = [&](plume::RenderBarrierStages stages,
                        std::initializer_list<std::pair<HostImage*, Layout>> changes) {
    plume::RenderTextureBarrier barriers[4];
    uint32_t count = 0;
    for (const auto& ch : changes) {
      barriers[count++] = plume::RenderTextureBarrier(ch.first->texture.get(), ch.second);
      ch.first->layout = ch.second;
    }
    list->barriers(stages, nullptr, 0, barriers, count);
  };

  const uint32_t noise_frame = uint32_t(scene_noise::NoiseIndex(frame_));

  list->setComputePipelineLayout(compute_layout_.get());
  list->setComputeDescriptorSet(heap_->texture_set(), 0);
  list->setComputeDescriptorSet(heap_->texture_set(), 1);
  list->setComputeDescriptorSet(heap_->sampler_set(), 2);
  list->setComputeDescriptorSet(cb_set_[frame_slot].get(), 3);

  // 0. Physically Based Sky 256x128 LUT (runs BEFORE cloud march so clouds sample PBR sky 1:1)
  if (pbr_on && sky_lut_.texture && sky_delta_lut_.texture && pbrsky_uav_) {
    pass_timing_->Mark(list, "clouds pbrsky lut");
    transition(Stage::COMPUTE,
               {{&sky_lut_, Layout::GENERAL}, {&sky_delta_lut_, Layout::GENERAL}});
    list->setComputeDescriptorSet(pbrsky_uav_.get(), 4);
    list->setPipeline(pbrsky_cs_pipeline_.get());
    ComputePush sky_push{};
    sky_push.dim_slots[0] = kSkyLutWidth;
    sky_push.dim_slots[1] = kSkyLutHeight;
    sky_push.extra[3] = noise_frame;
    list->setComputePushConstants(0, &sky_push, 0, sizeof(sky_push));
    list->dispatch((kSkyLutWidth + 7u) / 8u, (kSkyLutHeight + 7u) / 8u, 1u);
    transition(Stage::COMPUTE | Stage::GRAPHICS,
               {{&sky_lut_, Layout::SHADER_READ}, {&sky_delta_lut_, Layout::SHADER_READ}});
    pbrsky_ready_ = true;
  }

  if (clouds_on) {
    const uint32_t write_hist = hist_parity_ ^ 1u;
    const uint32_t read_hist = hist_parity_;

    // 1. Primary raymarch
    pass_timing_->Mark(list, "clouds march");
    transition(Stage::COMPUTE, {{&cur_tex_, Layout::GENERAL}, {&depth_tex_, Layout::GENERAL}});
    list->setComputeDescriptorSet(march_uav_.get(), 4);
    list->setPipeline(march_pipeline_.get());
    ComputePush push{};
    push.dim_slots[0] = march_w;
    push.dim_slots[1] = march_h;
    push.extra[3] = noise_frame;
    list->setComputePushConstants(0, &push, 0, sizeof(push));
    list->dispatch((march_w + 7u) / 8u, (march_h + 7u) / 8u, 1u);

    // 2. Temporal resolve
    pass_timing_->Mark(list, "clouds resolve");
    transition(Stage::COMPUTE, {{&cur_tex_, Layout::SHADER_READ},
                                {&depth_tex_, Layout::SHADER_READ},
                                {&hist_[read_hist], Layout::SHADER_READ},
                                {&hist_[write_hist], Layout::GENERAL}});
    list->setComputeDescriptorSet(resolve_uav_[write_hist].get(), 4);
    list->setPipeline(resolve_pipeline_.get());
    push.dim_slots[2] = cur_tex_.slot;
    push.dim_slots[3] = depth_tex_.slot;
    push.extra[0] = hist_[read_hist].slot;
    push.extra[2] = reset_hist ? 1u : 0u;
    list->setComputePushConstants(0, &push, 0, sizeof(push));
    list->dispatch((march_w + 7u) / 8u, (march_h + 7u) / 8u, 1u);

    hist_parity_ = write_hist;
    hist_valid_ = true;

    // 3. 512x128 upper-hemisphere panorama (for reflections & sun-shaft occlusion)
    if (want_pano && pano_[0].texture && pano_[1].texture) {
      const uint32_t write_pano = pano_parity_ ^ 1u;
      const uint32_t read_pano = pano_parity_;
      pass_timing_->Mark(list, "clouds pano");
      transition(Stage::COMPUTE,
                 {{&pano_[read_pano], Layout::SHADER_READ}, {&pano_[write_pano], Layout::GENERAL}});
      list->setComputeDescriptorSet(pano_uav_[write_pano].get(), 4);
      list->setPipeline(pano_pipeline_.get());
      ComputePush pano_push{};
      pano_push.dim_slots[0] = kPanoWidth;
      pano_push.dim_slots[1] = kPanoHeight;
      pano_push.dim_slots[2] = pano_[read_pano].slot;
      pano_push.extra[2] = pano_ready_ ? 0u : 1u;
      pano_push.extra[3] = noise_frame;
      list->setComputePushConstants(0, &pano_push, 0, sizeof(pano_push));
      list->dispatch((kPanoWidth + 7u) / 8u, (kPanoHeight + 7u) / 8u, 1u);
      transition(Stage::GRAPHICS | Stage::COMPUTE, {{&pano_[write_pano], Layout::SHADER_READ}});
      pano_parity_ = write_pano;
      pano_ready_ = true;
    } else if (!want_pano) {
      pano_ready_ = false;
    }

    transition(Stage::GRAPHICS,
               {{&hist_[hist_parity_], Layout::SHADER_READ}, {&depth_tex_, Layout::SHADER_READ}});
  }

  // 4. Composite PBR Sky + Volumetric Clouds onto main HDR colour target BEFORE SunShafts::RecordSky()
  edram_->Transition(list, *depth_target, Layout::SHADER_READ);
  edram_->Transition(list, *colour_target, Layout::COLOR_WRITE);

  const uint32_t bucket = SampleBucket(colour_target->host_samples);
  list->setFramebuffer(framebuffer);
  const plume::RenderViewport viewport{0.0f, 0.0f, float(render_w), float(render_h)};
  list->setViewports(&viewport, 1);
  const plume::RenderRect scissor(0, 0, int32_t(render_w), int32_t(render_h));
  list->setScissors(&scissor, 1);
  passes_->Bind(list, nullptr);

  if (pbr_on && pbrsky_ready_ && pbrsky_ps_pipelines_[bucket]) {
    pass_timing_->Mark(list, "clouds pbrsky composite");
    PbrSkyPush pbr_push{};
    pbr_push.cam_right[0] = float(live_right[0]);
    pbr_push.cam_right[1] = float(live_right[1]);
    pbr_push.cam_right[2] = float(live_right[2]);
    pbr_push.cam_right[3] = tan_x;
    pbr_push.cam_up[0] = float(live_up[0]);
    pbr_push.cam_up[1] = float(live_up[1]);
    pbr_push.cam_up[2] = float(live_up[2]);
    pbr_push.cam_up[3] = tan_y;
    pbr_push.cam_fwd[0] = float(live_fwd[0]);
    pbr_push.cam_fwd[1] = float(live_fwd[1]);
    pbr_push.cam_fwd[2] = float(live_fwd[2]);
    pbr_push.cam_fwd[3] = 1e-5f;
    pbr_push.slots[0] = depth_slot;
    pbr_push.slots[1] = sky_delta_lut_.slot;
    pbr_push.slots[2] = colour_target->host_samples;
    pbr_push.slots[3] = (render_w & 0xFFFFu) | ((render_h & 0xFFFFu) << 16u);
    list->setPipeline(pbrsky_ps_pipelines_[bucket].get());
    list->setGraphicsPushConstants(0, &pbr_push, 0, sizeof(pbr_push));
    list->drawInstanced(3, 1, 0, 0);
  }

  if (clouds_on && composite_pipelines_[bucket]) {
    pass_timing_->Mark(list, "clouds composite");
    CompositePush comp_push{};
    comp_push.slots[0] = depth_slot;
    comp_push.slots[1] = (settings_.debug_view == clouds::DebugView::kMarch)
                             ? cur_tex_.slot
                             : hist_[hist_parity_].slot;
    comp_push.slots[2] = (settings_.debug_view == clouds::DebugView::kPano && pano_ready_)
                             ? pano_[pano_parity_].slot
                             : depth_tex_.slot;
    comp_push.slots[3] = (colour_target->host_samples & 0xFFu) |
                         (uint32_t(settings_.debug_view) << 8u);
    comp_push.sizes[0] = float(render_w);
    comp_push.sizes[1] = float(render_h);
    comp_push.sizes[2] = float(march_w);
    comp_push.sizes[3] = float(march_h);
    comp_push.lin[0] = float(live_proj.m[2][2]);
    comp_push.lin[1] = float(live_proj.m[2][3]);
    comp_push.lin[2] = float(live_proj.m[3][2]);
    comp_push.lin[3] = float(live_proj.m[3][3]);
    comp_push.lens[0] = tan_x;
    comp_push.lens[1] = tan_y;
    comp_push.lens[2] = sky_.hdr_exposure;
    comp_push.lens[3] = exp_factor;

    list->setPipeline(composite_pipelines_[bucket].get());
    list->setGraphicsPushConstants(0, &comp_push, 0, sizeof(comp_push));
    list->drawInstanced(3, 1, 0, 0);
  }

  list->setFramebuffer(nullptr);
  pass_timing_->Mark(list, "after clouds");

  if (!first_logged_) {
    first_logged_ = true;
    REXLOG_INFO("{} active: {}x{} march -> {}x{} host ({}x{} guest, {}x MSAA), exp_bias={} (x{:.1f}), "
                "vs_pose={}, pano={} ({}x{}), sun=({:.2f},{:.2f},{:.2f}) hdr_exp={:.3f} "
                "cloud=({:.2f},{:.2f},{:.2f}) top=({:.2f},{:.2f},{:.2f}) sky=({:.2f},{:.2f},{:.2f})",
                kPrefix, march_w, march_h, render_w, render_h, pic_w, pic_h,
                colour_target->host_samples, exp_bias_, exp_factor, used_vs_pose ? "live" : "anchor",
                pano_ready_ ? "on" : "off", kPanoWidth, kPanoHeight,
                sky_.sun_dir[0], sky_.sun_dir[1], sky_.sun_dir[2], sky_.hdr_exposure,
                sky_.cloud_col[0], sky_.cloud_col[1], sky_.cloud_col[2],
                sky_.top_cloud_col[0], sky_.top_cloud_col[1], sky_.top_cloud_col[2],
                sky_.sky_zenith[0], sky_.sky_zenith[1], sky_.sky_zenith[2]);
  }

  // Always-on lightweight hourly / weather-change sky telemetry (at most ~24 lines per 24h cycle)
  {
    const int32_t cur_hour_bin = (cur_hour >= 0.0f && cur_hour < 24.0f) ? int32_t(std::floor(cur_hour)) : -1;
    const float w_mcla[4] = {w[1], w[2], w[4], w[5]};
    int32_t dom_weather = 0;
    for (int32_t i = 1; i < 4; ++i) {
      if (w_mcla[i] > w_mcla[dom_weather]) dom_weather = i;
    }
    if ((cur_hour_bin >= 0 && cur_hour_bin != last_logged_hour_) || dom_weather != last_logged_weather_) {
      last_logged_hour_ = cur_hour_bin;
      last_logged_weather_ = dom_weather;
      static constexpr const char* kWNames[4] = {"Nice", "Cloudy", "Stormy", "Foggy"};
      REXLOG_INFO("{} sky: h={:.2f} w={}({:.2f},{:.2f},{:.2f},{:.2f}) sun_y={:.2f} "
                  "hdr_exp={:.3f} sun_exp={:.3f} bias={} sky=({:.2f},{:.2f},{:.2f}) "
                  "azW=({:.2f},{:.2f},{:.2f}) azE=({:.2f},{:.2f},{:.2f}) azH={:.2f} azS={:.2f} "
                  "cld=({:.2f},{:.2f},{:.2f}) top=({:.2f},{:.2f},{:.2f}) sunC=({:.2f},{:.2f},{:.2f}) "
                  "set=({:.2f},{:.2f},{:.2f}) inscat={:.2f} moonV={:.2f} pbr={}({:.2f}/{:.2f}/{:.2f}/{:.2f})",
                  kPrefix, cur_hour, kWNames[dom_weather], w_mcla[0], w_mcla[1], w_mcla[2], w_mcla[3],
                  sky_.sun_dir[1], sky_.hdr_exposure, sky_.hdr_sun_exposure, exp_bias_,
                  sky_.sky_zenith[0], sky_.sky_zenith[1], sky_.sky_zenith[2],
                  sky_.sky_az_west[0], sky_.sky_az_west[1], sky_.sky_az_west[2],
                  sky_.sky_az_east[0], sky_.sky_az_east[1], sky_.sky_az_east[2],
                  sky_.az_height, sky_.az_strength,
                  sky_.cloud_col[0], sky_.cloud_col[1], sky_.cloud_col[2],
                  sky_.top_cloud_col[0], sky_.top_cloud_col[1], sky_.top_cloud_col[2],
                  sky_.sun_col[0], sky_.sun_col[1], sky_.sun_col[2],
                  sky_.sunset_col[0], sky_.sunset_col[1], sky_.sunset_col[2],
                  sky_.inscattering_range, sky_.moon_vis,
                  pbr_on ? "on" : "off", settings_.pbr_sky_strength, settings_.pbr_sky_exposure,
                  settings_.pbr_sky_palette, settings_.pbr_sky_blue_depth);
    }
  }

  // Diagnostic probe (only when a cloud debug view is active so normal logs stay clean)
  if (settings_.debug_view != clouds::DebugView::kOff &&
      (probe_last_frame_ == 0 || (frame_ - probe_last_frame_) >= 180u ||
       (sky_ps_id_ != 0 && sky_ps_id_ != probe_last_sky_ps_))) {
    probe_last_frame_ = frame_;
    probe_last_sky_ps_ = sky_ps_id_;
    const char* cam_src = (draw_camera_ && draw_camera_confirmed_ &&
                           draw_camera_samples_ == depth_samples)
                              ? "draw_cam"
                              : (used_vs_pose ? "vs_inv" : "anchor");
    REXLOG_INFO("[clouds-probe] f={} world={} cam={} reads={} conf={} pos=({:.1f},{:.1f},{:.1f}) "
                "fwd=({:.2f},{:.2f},{:.2f}) right=({:.2f},{:.2f},{:.2f}) up=({:.2f},{:.2f},{:.2f}) "
                "tan=({:.3f},{:.3f}) anchor_pos=({:.1f},{:.1f},{:.1f}) pre_col_only={} pre_fog={} post_fog={}",
                frame_, int(world), cam_src, draw_camera_reads_, draw_camera_confirmed_,
                live_pos[0], live_pos[1], live_pos[2],
                live_fwd[0], live_fwd[1], live_fwd[2],
                live_right[0], live_right[1], live_right[2],
                live_up[0], live_up[1], live_up[2],
                tan_x, tan_y,
                cam_cur_.position[0], cam_cur_.position[1], cam_cur_.position[2],
                pre_copy_color_only_draws_, pre_copy_fog_draws_, post_copy_fog_draws_);
    REXLOG_INFO("[clouds-probe] sky_vs={:016X} sky_ps={:016X} hour={:.2f} "
                "sun=({:.2f},{:.2f},{:.2f}) sun_col=({:.2f},{:.2f},{:.2f}) hdr_exp={:.3f} sun_exp={:.3f} "
                "moon_dir=({:.2f},{:.2f},{:.2f}) moon_col=({:.2f},{:.2f},{:.2f}) moon_vis={:.3f} "
                "fog=({:.2f},{:.2f},{:.2f},{:.2f}) seen={}",
                sky_vs_id_, sky_ps_id_, cur_hour,
                sky_.sun_dir[0], sky_.sun_dir[1], sky_.sun_dir[2],
                sky_.sun_col[0], sky_.sun_col[1], sky_.sun_col[2],
                sky_.hdr_exposure, sky_.hdr_sun_exposure,
                sky_.moon_dir[0], sky_.moon_dir[1], sky_.moon_dir[2],
                sky_.moon_col[0], sky_.moon_col[1], sky_.moon_col[2], sky_.moon_vis,
                fog_col_[0], fog_col_[1], fog_col_[2], fog_col_[3], fog_seen_);
    REXLOG_INFO("[clouds-probe] sky_raw c79=({:.2f},{:.2f},{:.2f},{:.2f}) c80=({:.2f},{:.2f},{:.2f},{:.2f}) "
                "c81=({:.2f},{:.2f},{:.2f},{:.2f}) c82=({:.2f},{:.2f},{:.2f},{:.2f}) c83=({:.2f},{:.2f},{:.2f},{:.2f}) "
                "zen=({:.2f},{:.2f},{:.2f}) azW=({:.2f},{:.2f},{:.2f}) cld=({:.2f},{:.2f},{:.2f}) top=({:.2f},{:.2f},{:.2f})",
                raw_sky_moon_regs_[0][0], raw_sky_moon_regs_[0][1], raw_sky_moon_regs_[0][2], raw_sky_moon_regs_[0][3],
                raw_sky_moon_regs_[1][0], raw_sky_moon_regs_[1][1], raw_sky_moon_regs_[1][2], raw_sky_moon_regs_[1][3],
                raw_sky_moon_regs_[2][0], raw_sky_moon_regs_[2][1], raw_sky_moon_regs_[2][2], raw_sky_moon_regs_[2][3],
                raw_sky_moon_regs_[3][0], raw_sky_moon_regs_[3][1], raw_sky_moon_regs_[3][2], raw_sky_moon_regs_[3][3],
                raw_sky_moon_regs_[4][0], raw_sky_moon_regs_[4][1], raw_sky_moon_regs_[4][2], raw_sky_moon_regs_[4][3],
                sky_.sky_zenith[0], sky_.sky_zenith[1], sky_.sky_zenith[2],
                sky_.sky_az_west[0], sky_.sky_az_west[1], sky_.sky_az_west[2],
                sky_.cloud_col[0], sky_.cloud_col[1], sky_.cloud_col[2],
                sky_.top_cloud_col[0], sky_.top_cloud_col[1], sky_.top_cloud_col[2]);
  }

  return true;
}

void VolumetricClouds::OnPresent() {}

bool VolumetricClouds::BeforeResolve(const ResolveRecord& record, plume::RenderCommandList* list) {
  const bool want_env_clouds = settings_.reflections && pano_ready_;
  const bool want_env_pbr = settings_.pbr_sky_enable && pbrsky_ready_;
  if (!active_this_frame_ || (!want_env_clouds && !want_env_pbr) || env_composited_this_frame_) {
    return false;
  }
  if (!list || !edram_ || !passes_ || !pass_timing_) return false;
  if (record.flags & (kEventSurfaceUnreadable | kEventStackUnreadable)) return false;

  // Match the 512x256 dual-paraboloid environment map base-level resolve (side_view_env.cpp:
  // colour k_2_10_10_10_FLOAT at tile 416, depth kD24FS8 at tile 0, pitch 520, samples 4, level 0).
  if ((record.resolve_flags & 7u) != 0u || record.dest_level != 0u) return false;
  const RegisterWindow pre(record.state.pre, guest::kEventWindowBegin, guest::kEventWindowBytes);
  const bool bound = pre.DeviceDword(guest::kDevColorSurfaces) != 0;
  xreg::RB_SURFACE_INFO surface_info;
  surface_info.value = pre.Register(guest::reg::kRbSurfaceInfo);
  if (uint16_t(surface_info.surface_pitch) != 520u ||
      uint8_t(MsaaSampleCount(surface_info.msaa_samples)) != 4u) {
    return false;
  }
  xreg::RB_COLOR_INFO color_info;
  color_info.value = bound ? LoadBe32(record.state.surfaces[0] + 0x1C)
                           : pre.Register(guest::reg::kRbColorInfo);
  const uint16_t base_tiles = uint16_t(color_info.color_base | (color_info.color_base_bit_11 << 11));
  if (base_tiles != 416u) return false;

  EdramKey env_colour_key{};
  env_colour_key.base_tiles = 416;
  env_colour_key.pitch = 520;
  env_colour_key.depth = 0;
  env_colour_key.format = uint8_t(xe::ColorRenderTargetFormat::k_2_10_10_10_FLOAT);
  env_colour_key.samples = 4;

  EdramKey env_depth_key{};
  env_depth_key.base_tiles = 0;
  env_depth_key.pitch = 520;
  env_depth_key.depth = 1;
  env_depth_key.format = uint8_t(xe::DepthRenderTargetFormat::kD24FS8);
  env_depth_key.samples = 4;

  auto get_target = [&](const EdramKey& key) -> EdramTargets::Target* {
    const EdramTargets::Target* found = edram_->Find(key);
    if (!found || !found->texture) return nullptr;
    bool unset = false;
    return edram_->Get(key, found->height, found->scale, 0, list, &unset);
  };

  EdramTargets::Target* colour = get_target(env_colour_key);
  EdramTargets::Target* depth = get_target(env_depth_key);
  if (!colour || !depth || !colour->texture || !depth->texture) return false;
  if (!EnsurePipelines(colour->host_samples)) return false;

  const uint32_t bucket = SampleBucket(colour->host_samples);
  if (want_env_clouds && !env_composite_pipelines_[bucket]) {
    plume::RenderBlendDesc blend = {};
    blend.blendEnabled = true;
    blend.srcBlend = plume::RenderBlend::ONE;
    blend.dstBlend = plume::RenderBlend::SRC_ALPHA;
    blend.blendOp = plume::RenderBlendOperation::ADD;
    blend.srcBlendAlpha = plume::RenderBlend::ZERO;
    blend.dstBlendAlpha = plume::RenderBlend::ONE;
    blend.blendOpAlpha = plume::RenderBlendOperation::ADD;
    blend.renderTargetWriteMask = kWriteRgb;
    const bool ms = colour->host_samples > 1;
    env_composite_pipelines_[bucket] = passes_->CreatePipeline(
        passes_->layout(), *env_composite_shaders_[ms ? 1 : 0],
        plume::RenderFormat::R16G16B16A16_FLOAT, blend, colour->host_samples,
        "clouds env composite");
    if (!env_composite_pipelines_[bucket]) return false;
  }

  uint32_t depth_slot = 0;
  uint32_t stencil_slot = 0;
  if (!edram_->SampleSlots(*depth, &depth_slot, &stencil_slot)) return false;

  EdramTargets::Target* only[1] = {colour};
  plume::RenderFramebuffer* framebuffer = edram_->Framebuffer(only, 1, nullptr);
  if (!framebuffer) return false;

  pass_timing_->Mark(list, "clouds env composite");
  edram_->Transition(list, *depth, plume::RenderTextureLayout::SHADER_READ);
  edram_->Transition(list, *colour, plume::RenderTextureLayout::COLOR_WRITE);

  struct EnvPush {
    uint32_t slots[4];
    float sizes[4];
  };
  const uint32_t env_w = colour->scale.Edge(512u);
  const uint32_t env_h = colour->scale.Edge(256u);
  const int32_t env_bias = static_cast<int32_t>(color_info.color_exp_bias);
  const float env_exp = std::ldexp(1.0f, std::clamp(env_bias, -8, 12));
  const float main_exp = std::ldexp(1.0f, std::clamp(exp_bias_, -8, 12));
  EnvPush push{};
  push.slots[0] = depth_slot;
  push.slots[1] = want_env_clouds ? pano_[pano_parity_].slot : kInvalidBindlessSlot;
  push.slots[2] = depth->host_samples;
  push.slots[3] = want_env_pbr ? sky_delta_lut_.slot : kInvalidBindlessSlot;
  push.sizes[0] = float(env_w);
  push.sizes[1] = float(env_h);
  push.sizes[2] = 1e-5f;
  push.sizes[3] = env_exp / std::max(main_exp, 1e-4f);

  list->setFramebuffer(framebuffer);
  const plume::RenderViewport viewport{0.0f, 0.0f, float(env_w), float(env_h)};
  list->setViewports(&viewport, 1);
  const plume::RenderRect scissor(0, 0, int32_t(env_w), int32_t(env_h));
  list->setScissors(&scissor, 1);
  passes_->Bind(list, nullptr);

  if (want_env_pbr && pbrsky_ps_pipelines_[bucket]) {
    PbrSkyPush pbr_env_push{};
    pbr_env_push.cam_fwd[3] = 1e-5f;
    pbr_env_push.slots[0] = depth_slot;
    pbr_env_push.slots[1] = sky_delta_lut_.slot;
    pbr_env_push.slots[2] = (depth->host_samples & 0xFFFFu) | 0x10000u;  // bit 16 = dual-paraboloid env
    pbr_env_push.slots[3] = (env_w & 0xFFFFu) | ((env_h & 0xFFFFu) << 16u);
    list->setPipeline(pbrsky_ps_pipelines_[bucket].get());
    list->setGraphicsPushConstants(0, &pbr_env_push, 0, sizeof(pbr_env_push));
    list->drawInstanced(3, 1, 0, 0);
  }

  if (want_env_clouds) {
    list->setPipeline(env_composite_pipelines_[bucket].get());
    list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    list->drawInstanced(3, 1, 0, 0);
  }
  list->setFramebuffer(nullptr);
  pass_timing_->Mark(list, "after clouds env");

  env_composited_this_frame_ = true;
  if (!env_first_logged_) {
    env_first_logged_ = true;
    REXLOG_INFO("{} env map active: {}x{} ({}x MSAA), clouds={}, pbr_sky={}, env_bias={} (ratio={:.3f})",
                kPrefix, env_w, env_h, colour->host_samples, want_env_clouds ? "on" : "off",
                want_env_pbr ? "on" : "off", env_bias, push.sizes[3]);
  }
  return true;
}

bool VolumetricClouds::NeedsSkyConstantPatch(uint64_t ps_identity) const {
  if (!active_this_frame_ || settings_.quality == clouds::Quality::kOff ||
      !settings_.hide_vanilla_2d || settings_.native_2d_opacity >= 0.999f) {
    return false;
  }
  return FindSkyMap(ps_identity) != nullptr;
}

void VolumetricClouds::PatchSkyConstants(uint64_t ps_identity, uint8_t* host_ps_bank) const {
  const SkyRegMap* m = FindSkyMap(ps_identity);
  if (!m || !host_ps_bank) return;

  const float opacity = std::clamp(settings_.native_2d_opacity, 0.0f, 1.0f);
  auto read_host_f = [&](uint8_t reg, uint32_t comp) -> float {
    float v = 0.0f;
    std::memcpy(&v, host_ps_bank + size_t(reg) * 16u + size_t(comp) * 4u, 4u);
    return v;
  };
  auto write_host_f = [&](uint8_t reg, uint32_t comp, float v) {
    std::memcpy(host_ps_bank + size_t(reg) * 16u + size_t(comp) * 4u, &v, 4u);
  };

  if (opacity <= 0.001f) {
    // xSkyhat computes r0.w = saturate(4.0 * ray.y - CloudFadeOut.x); 10.0 > 4.0 guarantees 0.0
    // across the entire upper hemisphere (2.0 only hid clouds below 30 deg elevation!).
    write_host_f(m->cloud_fade_out, 0, 10.0f);
    write_host_f(m->cloud_thickness, 1, 0.0f);
    write_host_f(m->top_cloud_params, 2, 0.0f);
    return;
  }

  // Lower 2D clouds: r2.z = saturate(CloudThickness.y * r0.x) with r0.x in [0, 1].
  // MCLA authors CloudThickness.y as a steep edge factor (~10-50), so multiplying by opacity still
  // saturated to 1.0. Capping it at `opacity` bounds peak lower-cloud alpha directly to [0..opacity].
  const float orig_lower_edge = read_host_f(m->cloud_thickness, 1);
  write_host_f(m->cloud_thickness, 1, std::min(orig_lower_edge, opacity));

  // Upper 2D clouds: r1.w = saturate(r0.w * TopCloud.z - TopCloud.x) with r0.w in [0, 1].
  // Capping (TopCloud.z - TopCloud.x) at `opacity` bounds peak upper-cloud alpha directly to [0..opacity].
  const float orig_top_bias = read_host_f(m->top_cloud_params, 0);
  const float orig_top_thresh = read_host_f(m->top_cloud_params, 2);
  const float orig_peak = std::max(orig_top_thresh - orig_top_bias, 0.0f);
  write_host_f(m->top_cloud_params, 2, orig_top_bias + std::min(orig_peak, opacity));

  // Scale cloud underside shadow strength proportionally so faded 2D clouds stay soft and airy.
  if (m->cloud_shadow != 0) {
    write_host_f(m->cloud_shadow, 0, read_host_f(m->cloud_shadow, 0) * opacity);
  }
}

}  // namespace mcla::gpu
