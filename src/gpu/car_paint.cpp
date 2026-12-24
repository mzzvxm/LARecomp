// MCLA GPU renderer -- paint-aware GTR/GGX specular & procedural raindrops (see car_paint.h).

#include "car_paint.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include <rex/logging/log_category.h>

#include "car_dump_rules.h"
#include "draw_decode.h"
#include "mc_engine/gameplay/time_of_day.h"
#include "menu_world.h"
#include "settings/larecomp_settings.h"
#include "shaderpack/variants/car_paint.h"
#include "shaderpack/variants/car_selfrefl.h"
#include "world_clock.h"

namespace mcla::gpu {

namespace car_paint {
namespace {

class CarPaintSettingsOwner final : public rex::SettingOwner {
 public:
  CarPaintSettingsOwner() : SettingOwner("larecomp") { larecomp::settings::RegisterExtraOwner(*this); }

  REX_SETTING(bool, mcla_gpu_car_paint, true,
              "Enable paint-aware GTR/GGX sun & moon specular and procedural raindrops on vehicle paint and windows. Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_ggx_strength, 1.00,
              "GTR/GGX direct sun & moon specular intensity on vehicle paint and glass (0.0 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_gtr_gamma, 1.85,
              "GTR specular tail exponent (2.0 = GGX, 1.85 = automotive clearcoat halo, higher = tighter core; 1.25 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_flake_spec, 1.00,
              "Metallic / pearlescent / sparkle flake secondary specular boost (0.0 to 3.0). Live.");

  REX_SETTING(bool, mcla_gpu_car_paint_rain_enable, true,
              "Enable procedural object-space raindrops on vehicle bodies and windows during rainy weather. Live.");
  REX_SETTING(bool, mcla_gpu_car_paint_rain_auto, true,
              "Automatically drive vehicle raindrops from MCLA's live Stormy weather weight and road wetness. Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_amount, 0.00,
              "Manual vehicle raindrop amount when rain_auto is off, or minimum rain floor when > 0 (0.0 to 1.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_body_density, 1.00,
              "Car body paint raindrop density multiplier (0.0 to 2.5). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_window_density, 0.80,
              "Car windshield and window raindrop density multiplier (0.0 to 2.5). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_running, 1.00,
              "Running raindrop streak intensity on side panels, bumpers, hood, and windows (0.0 to 2.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_speed, 0.20,
              "Raindrop animation speed multiplier (synced to MCLA game clock; 0.05 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_size, 1.00,
              "Raindrop physical size scale on vehicle panels and windows (0.15 to 2.5). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_bump, 0.85,
              "Car body paint raindrop surface-gradient normal perturbation strength (0.0 to 2.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_window_bump, 0.80,
              "Car window raindrop emboss, refraction, and reflection bump strength (0.0 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_wet_gloss, 1.00,
              "Wet clearcoat darkening and roughness sharpening during rain (0.0 to 2.0). Live.");

  REX_SETTING(rex::i32, mcla_gpu_car_paint_debug, 0,
              "Car paint debug view: 0=Off, 1=Rain Mask, 2=Paint Finish Class, 3=GTR Specular Only. Live.");
  REX_SETTING(bool, mcla_gpu_car_paint_log, false,
              "Periodically log [car-paint] telemetry (draw counts, gWorld inverse, DL0/DL1/DL4, sky, weather, rain). Live.");
};

CarPaintSettingsOwner& Owner() {
  static CarPaintSettingsOwner* owner = new CarPaintSettingsOwner();
  return *owner;
}

[[maybe_unused]] const CarPaintSettingsOwner& g_car_paint_settings_registered = Owner();

}  // namespace

void RegisterSettings() { (void)Owner(); }

SettingsSnapshot ReadSettings() {
  CarPaintSettingsOwner& o = Owner();
  SettingsSnapshot s;
  s.enable = o.mcla_gpu_car_paint.Get();
  s.ggx_strength = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_ggx_strength.Get()), 0.0f, 3.0f);
  s.gtr_gamma = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_gtr_gamma.Get()), 1.25f, 3.0f);
  s.flake_spec = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_flake_spec.Get()), 0.0f, 3.0f);

  s.rain_enable = o.mcla_gpu_car_paint_rain_enable.Get();
  s.rain_auto = o.mcla_gpu_car_paint_rain_auto.Get();
  s.rain_amount = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_amount.Get()), 0.0f, 1.0f);
  s.rain_body_density = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_body_density.Get()), 0.0f, 2.5f);
  s.rain_window_density = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_window_density.Get()), 0.0f, 2.5f);
  s.rain_running = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_running.Get()), 0.0f, 2.0f);
  s.rain_speed = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_speed.Get()), 0.05f, 3.0f);
  s.rain_size = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_size.Get()), 0.15f, 2.5f);
  s.rain_bump = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_bump.Get()), 0.0f, 2.0f);
  s.rain_window_bump = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_window_bump.Get()), 0.0f, 3.0f);
  s.wet_gloss = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_wet_gloss.Get()), 0.0f, 2.0f);

  s.debug_view = std::clamp(o.mcla_gpu_car_paint_debug.Get(), 0, 3);
  s.diagnostic_log = o.mcla_gpu_car_paint_log.Get();
  return s;
}

bool VariantSelected() { return Owner().mcla_gpu_car_paint.Get(); }

CarPaintConstants OffConstants() {
  CarPaintConstants c;
  c.sun[0] = 0.0f;
  c.sun[1] = 1.0f;
  c.sun[2] = 0.0f;
  c.sun[3] = 0.0f;
  c.light[3] = 2.0f;
  c.rain1[0] = 1.0f;
  return c;
}

}  // namespace car_paint

namespace {

struct SkyMapEntry {
  uint64_t ps_id;
  uint8_t sun_dir;
  uint8_t sun_col;
  uint8_t moon_pos;  // 0 if no moon uniform in this variant
  uint8_t moon_col;
  uint8_t moon_vis;
};

constexpr SkyMapEntry kSkyMaps[] = {
    {0xC7D5174E04D352E4ull, 65, 66, 0, 0, 0},       // xSkyhat ps_main
    {0x37BB7CE96694769Eull, 65, 66, 0, 0, 0},       // xSkyhat ps_main_cheap
    {0x45484886A2840899ull, 65, 66, 82, 81, 79},    // xSkyhat ps_main_withmoon
    {0xD3B9FE4A90C0EF08ull, 65, 66, 0, 0, 0},       // xSkyhat ps_main_withstarfield
    {0xCE703509D1285287ull, 65, 66, 83, 82, 80},    // xSkyhat ps_main_withstarfield_withmoon
};

const SkyMapEntry* FindSkyMap(uint64_t ps_id) {
  for (const SkyMapEntry& m : kSkyMaps) {
    if (m.ps_id == ps_id) return &m;
  }
  return nullptr;
}

float BankFloat(const uint8_t* bank, uint32_t reg, uint32_t comp) {
  return std::bit_cast<float>(LoadBe32(bank + reg * 16 + comp * 4));
}

bool ReadF3(const uint8_t* bank, uint32_t reg, float out[3]) {
  const float x = BankFloat(bank, reg, 0);
  const float y = BankFloat(bank, reg, 1);
  const float z = BankFloat(bank, reg, 2);
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
  out[0] = x;
  out[1] = y;
  out[2] = z;
  return true;
}

bool ReadF4(const uint8_t* bank, uint32_t reg, float out[4]) {
  const float x = BankFloat(bank, reg, 0);
  const float y = BankFloat(bank, reg, 1);
  const float z = BankFloat(bank, reg, 2);
  const float w = BankFloat(bank, reg, 3);
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(w)) return false;
  out[0] = x;
  out[1] = y;
  out[2] = z;
  out[3] = w;
  return true;
}

float Smoothstep(float edge0, float edge1, float x) {
  const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

// Inverts MCLA's full car model-to-world matrix (palette(bone c204.x) * gWorld(c0..c3)),
// matching car_dump::DecodeCarMatrices so raindrops stay 100% locked to the car body,
// chassis roll/pitch, doors, hood, and windows while driving and turning.
bool InvertCarWorldMatrix(const uint8_t* vs_bank, size_t vs_size,
                          float inv_m0[4], float inv_m1[4], float inv_m2[4]) {
  if (!vs_bank || vs_size < 64) return false;
  temporal::Mat4 model;
  if (vs_size >= car_dump::kRegisterCount * 16) {
    const car_dump::CarMatrices cm = car_dump::DecodeCarMatrices(vs_bank);
    if (!cm.finite) return false;
    model = cm.bone_valid ? cm.model : cm.world;
  } else {
    model = car_dump::BankMatrix(vs_bank, car_dump::kWorldRegister);
    if (!temporal::Finite(model)) return false;
  }

  // Row-vector convention (car_dump::TransformPoint):
  //   world = obj.x * model.m[0] + obj.y * model.m[1] + obj.z * model.m[2] + model.m[3]
  // So A * obj = world - t where columns of A are model.m[0], model.m[1], model.m[2].
  const double a00 = model.m[0][0], a01 = model.m[1][0], a02 = model.m[2][0];
  const double a10 = model.m[0][1], a11 = model.m[1][1], a12 = model.m[2][1];
  const double a20 = model.m[0][2], a21 = model.m[1][2], a22 = model.m[2][2];
  const double t[3] = {model.m[3][0], model.m[3][1], model.m[3][2]};

  const double c00 = a11 * a22 - a12 * a21;
  const double c01 = -(a10 * a22 - a12 * a20);
  const double c02 = a10 * a21 - a11 * a20;

  const double det = a00 * c00 + a01 * c01 + a02 * c02;
  if (!std::isfinite(det) || std::abs(det) < 1e-5 || std::abs(det) > 1e5) return false;

  const double inv_det = 1.0 / det;
  // Rows of (M^T)^-1 are transposes of cofactor matrix / det:
  const double m00 = c00 * inv_det;
  const double m01 = -(a01 * a22 - a02 * a21) * inv_det;
  const double m02 = (a01 * a12 - a02 * a11) * inv_det;

  const double m10 = c01 * inv_det;
  const double m11 = (a00 * a22 - a02 * a20) * inv_det;
  const double m12 = -(a00 * a12 - a02 * a10) * inv_det;

  const double m20 = c02 * inv_det;
  const double m21 = -(a00 * a21 - a01 * a20) * inv_det;
  const double m22 = (a00 * a11 - a01 * a10) * inv_det;

  inv_m0[0] = static_cast<float>(m00);
  inv_m0[1] = static_cast<float>(m01);
  inv_m0[2] = static_cast<float>(m02);
  inv_m0[3] = static_cast<float>(-(m00 * t[0] + m01 * t[1] + m02 * t[2]));

  inv_m1[0] = static_cast<float>(m10);
  inv_m1[1] = static_cast<float>(m11);
  inv_m1[2] = static_cast<float>(m12);
  inv_m1[3] = static_cast<float>(-(m10 * t[0] + m11 * t[1] + m12 * t[2]));

  inv_m2[0] = static_cast<float>(m20);
  inv_m2[1] = static_cast<float>(m21);
  inv_m2[2] = static_cast<float>(m22);
  inv_m2[3] = static_cast<float>(-(m20 * t[0] + m21 * t[1] + m22 * t[2]));
  return true;
}

constexpr uint32_t kVsLightPos0Reg = 16;
constexpr uint32_t kVsLightPos1Reg = 17;
constexpr uint32_t kVsLightCol0Reg = 39;
constexpr uint32_t kVsLightCol1Reg = 40;
constexpr uint32_t kVsReflectionReg = 43;
constexpr uint32_t kPsExpBiasReg = 27;
constexpr uint32_t kPsDl0Reg = 100;
constexpr uint32_t kPsDl1Reg = 101;
constexpr uint32_t kPsDl4Reg = 104;
constexpr uint32_t kLogIntervalFrames = 300;

void ExtractCarPointLight(const uint8_t* vs_bank, size_t vs_size, uint32_t pos_reg, uint32_t col_reg,
                          float out_pos[4], float out_col[4]) {
  for (int i = 0; i < 4; ++i) {
    out_pos[i] = 0.0f;
    out_col[i] = 0.0f;
  }
  if (!vs_bank || vs_size < (col_reg + 1) * 16) return;
  float pos[4], col[4];
  if (!ReadF4(vs_bank, pos_reg, pos) || !ReadF4(vs_bank, col_reg, col)) return;
  const float range = pos[3];
  const float weight = std::abs(col[3]);
  if (range <= 0.1f || range > 500.0f || weight <= 1e-4f) return;
  const float max_c = std::max({col[0], col[1], col[2]});
  if (max_c <= 1e-4f) return;
  out_pos[0] = pos[0];
  out_pos[1] = pos[1];
  out_pos[2] = pos[2];
  out_pos[3] = 1.0f / range;
  // Scale MCLA's light color + intensity weight to balanced linear HDR specular radiance.
  const float gain = std::min(weight, 4.0f) * 12.0f;
  out_col[0] = std::max(col[0], 0.0f) * gain;
  out_col[1] = std::max(col[1], 0.0f) * gain;
  out_col[2] = std::max(col[2], 0.0f) * gain;
  out_col[3] = 1.0f;
}

}  // namespace

CarPaintState::CarPaintState() { car_paint::RegisterSettings(); }

void CarPaintState::BeginFrame() {
  settings_ = car_paint::ReadSettings();

  if (settings_.diagnostic_log && ++frames_since_log_ >= kLogIntervalFrames) {
    LogDiagnostics();
  }

  // 1. Advance raindrop timer strictly in sync with MCLA's game clock (world_clock::Hour()).
  const uint32_t hour_jumps = world_clock::HourJumps();
  const float cur_hour = world_clock::Hour();

  // 2. Live engine weather weights: ONLY read guest memory once the game world is live (cur_hour >= 0),
  // NEVER during the save picker / boot overlay before the XEX image is loaded at 0x82000000!
  if (cur_hour >= 0.0f) {
    float mw[4] = {};
    if (Weather_GetWeights(mw)) {
      have_weather_weights_ = true;
      for (int i = 0; i < 4; ++i) weather_w_[i] = std::clamp(mw[i], 0.0f, 1.0f);
    }
  }
  float dt_s = 0.0f;
  if (hour_jumps != last_hour_jumps_) {
    last_hour_jumps_ = hour_jumps;
    prev_world_hour_ = cur_hour;
  } else if (cur_hour >= 0.0f) {
    if (prev_world_hour_ >= 0.0f) {
      const float dt_h = world_clock::HourStep(prev_world_hour_, cur_hour);
      if (dt_h > 0.0f && dt_h < 0.05f) {
        dt_s = dt_h * 360.0f;  // 1 MCLA game hour ~= 360 real seconds (1:1 real-time synced to game clock)
      }
    }
    prev_world_hour_ = cur_hour;
  }

  rain_time_s_ += dt_s * settings_.rain_speed;
  if (rain_time_s_ > 100000.0f) rain_time_s_ = std::fmod(rain_time_s_, 100000.0f);

  // 3. Compute target raindrop amount (suppress completely inside garages, menus, and non-rainy weathers).
  const bool world_live = (cur_hour >= 0.0f);
  const bool in_garage = world_live && menu_world::GarageLighting();
  float target_rain = 0.0f;
  if (settings_.enable && settings_.rain_enable && world_live && !in_garage) {
    if (settings_.rain_auto) {
      // Drive auto rain strictly from MCLA's live Stormy weather weight once Weather_GetWeights() is live,
      // so glossy/wet roads in Nice, Cloudy, or Foggy weather never falsely trigger raindrops.
      const float auto_rain = have_weather_weights_
                                  ? weather_w_[2]
                                  : (Smoothstep(0.25f, 0.72f, wetness_) * 0.85f);
      target_rain = std::clamp(std::max(auto_rain, settings_.rain_amount), 0.0f, 1.0f);
    } else {
      target_rain = settings_.rain_amount;
    }
  }

  if (!world_live || in_garage || !settings_.rain_auto) {
    smooth_rain_ = target_rain;
  } else if (dt_s > 0.0f) {
    // Smooth exponential fade in (~4s) and drying fade out (~7s) synced to MCLA's game clock.
    const float rate = (target_rain > smooth_rain_) ? 0.55f : 0.35f;
    const float alpha = 1.0f - std::exp(-dt_s * rate);
    smooth_rain_ += (target_rain - smooth_rain_) * alpha;
  } else if (std::abs(target_rain - smooth_rain_) > 0.002f) {
    // Allow smooth convergence even when switching weather from F4 while paused.
    const float step = 0.025f;
    if (target_rain > smooth_rain_) {
      smooth_rain_ = std::min(target_rain, smooth_rain_ + step);
    } else {
      smooth_rain_ = std::max(target_rain, smooth_rain_ - step);
    }
  }
  if (smooth_rain_ < 0.002f && target_rain <= 0.001f) {
    smooth_rain_ = 0.0f;
  }
}

void CarPaintState::OnMainDraw(const ConstantBanks::Banks& banks, uint64_t ps_identity) {
  if (!settings_.enable) return;

  if (banks.vs.size() >= (kVsReflectionReg + 1) * 16) {
    const float w = BankFloat(banks.vs.data(), kVsReflectionReg, 0);
    if (std::isfinite(w) && w >= 0.0f && w <= 1.0f && w > 0.001f) {
      wetness_ = wetness_ * 0.95f + w * 0.05f;
    }
  }

  const SkyMapEntry* m = FindSkyMap(ps_identity);
  if (!m) return;

  ++sky_draws_interval_;
  const uint8_t* ps = banks.ps.data();
  float sdir[3];
  if (ReadF3(ps, m->sun_dir, sdir)) {
    const float len = std::sqrt(sdir[0] * sdir[0] + sdir[1] * sdir[1] + sdir[2] * sdir[2]);
    if (len > 1e-4f) {
      sun_dir_[0] = sdir[0] / len;
      sun_dir_[1] = sdir[1] / len;
      sun_dir_[2] = sdir[2] / len;
      have_sky_ = true;
    }
  }
  ReadF3(ps, m->sun_col, sun_col_);

  if (m->moon_pos != 0) {
    float mp[3];
    if (ReadF3(ps, m->moon_pos, mp)) {
      const float mlen = std::sqrt(mp[0] * mp[0] + mp[1] * mp[1] + mp[2] * mp[2]);
      if (mlen > 1e-4f) {
        moon_dir_[0] = mp[0] / mlen;
        moon_dir_[1] = mp[1] / mlen;
        moon_dir_[2] = mp[2] / mlen;
      }
    }
    ReadF3(ps, m->moon_col, moon_col_);
    const float mv = BankFloat(ps, m->moon_vis, 0);
    if (std::isfinite(mv)) moon_vis_ = std::clamp(mv, 0.0f, 1.0f);
  } else {
    const float mx = -sun_dir_[0];
    const float my = std::max(-sun_dir_[1], 0.28f);
    const float mz = -sun_dir_[2];
    const float mlen = std::sqrt(mx * mx + my * my + mz * mz);
    if (mlen > 1e-4f) {
      moon_dir_[0] = mx / mlen;
      moon_dir_[1] = my / mlen;
      moon_dir_[2] = mz / mlen;
    }
    moon_col_[0] = 0.72f;
    moon_col_[1] = 0.84f;
    moon_col_[2] = 1.00f;
    moon_vis_ = Smoothstep(0.05f, -0.12f, sun_dir_[1]);
  }
}

void CarPaintState::FillConstants(const ConstantBanks::Banks& banks, uint64_t ps_identity,
                                  car_paint::CarPaintConstants* out) {
  if (!out) return;
  if (!settings_.enable) {
    *out = car_paint::OffConstants();
    return;
  }

  namespace sp = larecomp::shaderpack;
  if (ps_identity == sp::kCarPaint.key) {
    ++draws_custom_paint_;
    if (banks.ps.size() >= (kPsDl4Reg + 1) * 16) {
      ReadF4(banks.ps.data(), kPsDl0Reg, sample_dl0_);
      ReadF4(banks.ps.data(), kPsDl1Reg, sample_dl1_);
      ReadF4(banks.ps.data(), kPsDl4Reg, sample_dl4_);
      sample_exp_bias_ = BankFloat(banks.ps.data(), kPsExpBiasReg, 0);
      have_paint_sample_ = true;
    }
  } else if (ps_identity == sp::kTrafficPaint.key) {
    ++draws_traffic_paint_;
  } else if (ps_identity == sp::kCarGlass.key || ps_identity == sp::kInteriorGlass.key) {
    ++draws_car_glass_;
  } else if (ps_identity == sp::kTrafficGlass.key) {
    ++draws_traffic_glass_;
  } else if (ps_identity == sp::kOpaqueGlass.key) {
    ++draws_opaque_glass_;
  }

  // Overcast weather damping: stormy/cloudy/foggy skies soften direct sun/moon specular naturally.
  const float overcast = std::clamp(weather_w_[1] * 0.55f + weather_w_[2] * 0.85f + weather_w_[3] * 0.65f, 0.0f, 1.0f);
  const float weather_atten = 1.0f - overcast * 0.72f;

  // Choose active celestial light source: sun during day/twilight, moon at night.
  const float sun_elev = Smoothstep(-0.02f, 0.14f, sun_dir_[1]);
  float light_dir[3];
  float light_col[3];

  if (sun_elev > 0.01f) {
    const float max_c = std::max({sun_col_[0], sun_col_[1], sun_col_[2]});
    if (max_c > 0.015f) {
      light_dir[0] = sun_dir_[0];
      light_dir[1] = sun_dir_[1];
      light_dir[2] = sun_dir_[2];
      // Calibrated for MCLA's EDRAM expBias (0.0625) and dielectric clearcoat F0=0.04..0.07.
      const float scale = (24.0f * sun_elev * weather_atten) / max_c;
      light_col[0] = std::max(sun_col_[0], 0.0f) * scale;
      light_col[1] = std::max(sun_col_[1], 0.0f) * scale;
      light_col[2] = std::max(sun_col_[2], 0.0f) * scale;
    } else {
      // Stormy / heavily overcast sky where MCLA zeroes sun_col: soft overhead cool-sky specular.
      const float ox = sun_dir_[0] * 0.25f;
      const float oy = 0.96f;
      const float oz = sun_dir_[2] * 0.25f;
      const float olen = std::sqrt(ox * ox + oy * oy + oz * oz);
      light_dir[0] = ox / olen;
      light_dir[1] = oy / olen;
      light_dir[2] = oz / olen;
      const float overcast_gain = 5.5f * sun_elev;
      light_col[0] = 0.78f * overcast_gain;
      light_col[1] = 0.86f * overcast_gain;
      light_col[2] = 0.98f * overcast_gain;
    }
  } else {
    light_dir[0] = moon_dir_[0];
    light_dir[1] = moon_dir_[1];
    light_dir[2] = moon_dir_[2];
    const float max_c = std::max({moon_col_[0], moon_col_[1], moon_col_[2], 0.05f});
    const float scale = (6.50f * moon_vis_ * (0.45f + 0.55f * weather_atten)) / max_c;
    light_col[0] = std::max(moon_col_[0], 0.0f) * scale;
    light_col[1] = std::max(moon_col_[1], 0.0f) * scale;
    light_col[2] = std::max(moon_col_[2], 0.0f) * scale;
  }

  // Gate GTR/GGX specular enhancement behind the in-game "Physically Based Lighting" toggle
  // (mcla_gpu_pbr) while keeping procedural vehicle & window raindrops active regardless of that setting.
  const bool pbr_lighting_on = larecomp::settings::mcla_gpu_pbr.Get();
  out->sun[0] = light_dir[0];
  out->sun[1] = light_dir[1];
  out->sun[2] = light_dir[2];
  out->sun[3] = pbr_lighting_on ? settings_.ggx_strength : 0.0f;

  out->light[0] = light_col[0];
  out->light[1] = light_col[1];
  out->light[2] = light_col[2];
  out->light[3] = settings_.gtr_gamma;

  const bool is_glass_shader =
      (ps_identity == sp::kCarGlass.key || ps_identity == sp::kInteriorGlass.key ||
       ps_identity == sp::kTrafficGlass.key || ps_identity == sp::kOpaqueGlass.key);
  out->rain0[0] = settings_.rain_enable ? smooth_rain_ : 0.0f;
  out->rain0[1] = rain_time_s_;
  out->rain0[2] = settings_.rain_running;
  out->rain0[3] = is_glass_shader ? settings_.rain_window_bump : settings_.rain_bump;

  out->rain1[0] = settings_.rain_size;
  out->rain1[1] = settings_.flake_spec;
  out->rain1[2] = settings_.wet_gloss;
  out->rain1[3] = static_cast<float>(settings_.debug_view);

  if (InvertCarWorldMatrix(banks.vs.data(), banks.vs.size(), out->inv_m0, out->inv_m1, out->inv_m2)) {
    ++gworld_valid_;
  } else {
    ++gworld_invalid_;
    for (int i = 0; i < 4; ++i) {
      out->inv_m0[i] = 0.0f;
      out->inv_m1[i] = 0.0f;
      out->inv_m2[i] = 0.0f;
    }
  }

  // Extract MCLA's 2 nearest dynamic point lights (garage lights, traffic lights, tunnel/street lamps) from VS c16..17 / c39..40.
  ExtractCarPointLight(banks.vs.data(), banks.vs.size(), kVsLightPos0Reg, kVsLightCol0Reg, out->pt0_pos, out->pt0_col);
  ExtractCarPointLight(banks.vs.data(), banks.vs.size(), kVsLightPos1Reg, kVsLightCol1Reg, out->pt1_pos, out->pt1_col);
  // Pack separate car body and window raindrop density multipliers into unused .w channels.
  out->pt0_col[3] = settings_.rain_body_density;
  out->pt1_col[3] = settings_.rain_window_density;

  if (settings_.diagnostic_log && !logged_first_draw_ && draws_custom_paint_ > 0) {
    logged_first_draw_ = true;
    LogDiagnostics();
  }
}

void CarPaintState::LogDiagnostics() {
  const uint32_t total_draws = draws_custom_paint_ + draws_traffic_paint_ + draws_car_glass_ +
                               draws_traffic_glass_ + draws_opaque_glass_;
  if (total_draws > 0 || sky_draws_interval_ > 0) {
    REXLOG_INFO(
        "[car-paint] draws(paint={} traffic={} glass={} tglass={} oglass={}) gWorld(ok={} bad={}) "
        "sky(seen={} draws={} sun=({:.2f},{:.2f},{:.2f}) col=({:.2f},{:.2f},{:.2f}) moonVis={:.2f}) "
        "weather(ok={} N={:.2f} C={:.2f} S={:.2f} F={:.2f} wet={:.3f}) "
        "rain(amt={:.2f} t={:.2f}s hr={:.2f}) "
        "DL(ok={} DL0.yw=({:.3f},{:.2f}) DL1.yz=({:.3f},{:.3f}) DL4.y={:.3f} expBias={:.4f})",
        draws_custom_paint_, draws_traffic_paint_, draws_car_glass_, draws_traffic_glass_, draws_opaque_glass_,
        gworld_valid_, gworld_invalid_,
        have_sky_ ? 1 : 0, sky_draws_interval_,
        sun_dir_[0], sun_dir_[1], sun_dir_[2],
        sun_col_[0], sun_col_[1], sun_col_[2], moon_vis_,
        have_weather_weights_ ? 1 : 0,
        weather_w_[0], weather_w_[1], weather_w_[2], weather_w_[3], wetness_,
        smooth_rain_, rain_time_s_, world_clock::Hour(),
        have_paint_sample_ ? 1 : 0,
        sample_dl0_[1], sample_dl0_[3], sample_dl1_[1], sample_dl1_[2], sample_dl4_[1], sample_exp_bias_);
  }
  frames_since_log_ = 0;
  sky_draws_interval_ = 0;
  draws_custom_paint_ = 0;
  draws_traffic_paint_ = 0;
  draws_car_glass_ = 0;
  draws_traffic_glass_ = 0;
  draws_opaque_glass_ = 0;
  gworld_valid_ = 0;
  gworld_invalid_ = 0;
}

}  // namespace mcla::gpu
