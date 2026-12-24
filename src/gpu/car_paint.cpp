// MCLA GPU renderer -- paint-aware GTR/GGX specular & procedural raindrops (see car_paint.h).

#include "car_paint.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "draw_decode.h"
#include "mc_engine/gameplay/time_of_day.h"
#include "settings/larecomp_settings.h"
#include "world_clock.h"

namespace mcla::gpu {

namespace car_paint {
namespace {

class CarPaintSettingsOwner final : public rex::SettingOwner {
 public:
  CarPaintSettingsOwner() : SettingOwner("larecomp") { larecomp::settings::RegisterExtraOwner(*this); }

  REX_SETTING(bool, mcla_gpu_car_paint, true,
              "Enable paint-aware GTR/GGX sun & moon specular and procedural vehicle raindrops. Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_ggx_strength, 1.00,
              "GTR/GGX direct sun & moon specular intensity on vehicle paint (0.0 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_gtr_gamma, 2.00,
              "GTR specular tail exponent (2.0 = GGX, lower = wider clearcoat halo, higher = tighter core; 1.25 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_flake_spec, 1.00,
              "Metallic / pearlescent / sparkle flake secondary specular boost (0.0 to 3.0). Live.");

  REX_SETTING(bool, mcla_gpu_car_paint_rain_enable, true,
              "Enable procedural object-space raindrops on vehicle bodies during rainy weather. Live.");
  REX_SETTING(bool, mcla_gpu_car_paint_rain_auto, true,
              "Automatically drive vehicle raindrops from MCLA's live Stormy weather weight and road wetness. Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_amount, 0.00,
              "Manual vehicle raindrop amount when rain_auto is off, or minimum rain floor when > 0 (0.0 to 1.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_running, 1.00,
              "Running raindrop streak intensity on side panels, bumpers, and hood (0.0 to 2.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_speed, 1.00,
              "Raindrop animation speed multiplier (synced to MCLA game clock; 0.1 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_size, 1.00,
              "Raindrop physical size scale on vehicle panels (0.4 to 2.5). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_rain_bump, 0.85,
              "Raindrop surface-gradient normal perturbation strength (0.0 to 2.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_car_paint_wet_gloss, 1.00,
              "Wet clearcoat darkening and roughness sharpening during rain (0.0 to 2.0). Live.");

  REX_SETTING(rex::i32, mcla_gpu_car_paint_debug, 0,
              "Car paint debug view: 0=Off, 1=Rain Mask, 2=Paint Finish Class, 3=GTR Specular Only. Live.");
};

CarPaintSettingsOwner& Owner() {
  static CarPaintSettingsOwner owner;
  return owner;
}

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
  s.rain_running = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_running.Get()), 0.0f, 2.0f);
  s.rain_speed = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_speed.Get()), 0.1f, 3.0f);
  s.rain_size = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_size.Get()), 0.4f, 2.5f);
  s.rain_bump = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_rain_bump.Get()), 0.0f, 2.0f);
  s.wet_gloss = std::clamp(static_cast<float>(o.mcla_gpu_car_paint_wet_gloss.Get()), 0.0f, 2.0f);

  s.debug_view = std::clamp(o.mcla_gpu_car_paint_debug.Get(), 0, 3);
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

float Smoothstep(float edge0, float edge1, float x) {
  const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

constexpr uint32_t kVsReflectionReg = 43;

}  // namespace

CarPaintState::CarPaintState() { car_paint::RegisterSettings(); }

void CarPaintState::BeginFrame() {
  settings_ = car_paint::ReadSettings();

  // 1. Live engine weather weights: [0]=Nice, [1]=Cloudy, [2]=Stormy, [3]=Foggy.
  float mw[4] = {};
  if (Weather_GetWeights(mw)) {
    for (int i = 0; i < 4; ++i) weather_w_[i] = std::clamp(mw[i], 0.0f, 1.0f);
  }

  // 2. Advance raindrop timer strictly in sync with MCLA's game clock (world_clock::Hour()).
  // Pausing stops Hour() -> dt_s == 0 -> raindrops freeze cleanly; Zone slow-mo slows dt_s proportionally.
  const uint32_t hour_jumps = world_clock::HourJumps();
  const float cur_hour = world_clock::Hour();
  float dt_s = 0.0f;
  if (hour_jumps != last_hour_jumps_) {
    last_hour_jumps_ = hour_jumps;
    prev_world_hour_ = cur_hour;
  } else if (cur_hour >= 0.0f) {
    if (prev_world_hour_ >= 0.0f) {
      const float dt_h = world_clock::HourStep(prev_world_hour_, cur_hour);
      if (dt_h > 0.0f && dt_h < 0.05f) {
        dt_s = dt_h * 120.0f;  // 1 MCLA game hour ~= 120 real seconds
      }
    }
    prev_world_hour_ = cur_hour;
  }

  rain_time_s_ += dt_s * settings_.rain_speed;
  if (rain_time_s_ > 100000.0f) rain_time_s_ = std::fmod(rain_time_s_, 100000.0f);

  // 3. Compute target raindrop amount.
  float target_rain = 0.0f;
  if (settings_.enable && settings_.rain_enable) {
    if (settings_.rain_auto) {
      const float stormy = weather_w_[2];
      const float wet_signal = Smoothstep(0.25f, 0.72f, wetness_) * 0.85f;
      target_rain = std::clamp(std::max({stormy, wet_signal, settings_.rain_amount}), 0.0f, 1.0f);
    } else {
      target_rain = settings_.rain_amount;
    }
  }

  // Smoothly accumulate/evaporate in Auto mode (paused when game clock is paused); respond immediately in manual mode.
  if (!settings_.rain_auto) {
    smooth_rain_ = target_rain;
  } else if (dt_s > 0.0f) {
    const float rate = (target_rain > smooth_rain_) ? 0.35f : 0.18f;  // rain builds faster than it dries
    const float alpha = 1.0f - std::exp(-dt_s * rate);
    smooth_rain_ += (target_rain - smooth_rain_) * alpha;
  } else if (smooth_rain_ == 0.0f && target_rain > 0.0f) {
    // Initial frame on a rainy save load: initialize immediately so paused/intro frame already shows rain.
    smooth_rain_ = target_rain;
  }
}

void CarPaintState::OnMainDraw(const ConstantBanks::Banks& banks, uint64_t ps_identity) {
  if (!settings_.enable) return;

  // Capture road/world wetness from VS c43.x when valid (dry ~0.095, rainy ~0.5..1.0).
  if (banks.vs.size() >= (kVsReflectionReg + 1) * 16) {
    const float w = BankFloat(banks.vs.data(), kVsReflectionReg, 0);
    if (std::isfinite(w) && w >= 0.0f && w <= 1.0f && w > 0.001f) {
      wetness_ = wetness_ * 0.95f + w * 0.05f;
    }
  }

  const SkyMapEntry* m = FindSkyMap(ps_identity);
  if (!m) return;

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
    // Same lunar synthesis as clouds.cpp for xSkyhat ps_main_withstarfield (no moon registers).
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

void CarPaintState::FillConstants(car_paint::CarPaintConstants* out) const {
  if (!out) return;
  if (!settings_.enable) {
    *out = car_paint::OffConstants();
    return;
  }

  // Overcast weather damping: stormy/cloudy/foggy skies soften direct sun/moon specular naturally.
  const float overcast = std::clamp(weather_w_[1] * 0.55f + weather_w_[2] * 0.85f + weather_w_[3] * 0.65f, 0.0f, 1.0f);
  const float weather_atten = 1.0f - overcast * 0.76f;

  // Choose active celestial light source: sun during day/twilight, moon at night.
  const float sun_elev = Smoothstep(-0.02f, 0.14f, sun_dir_[1]);
  float light_dir[3];
  float light_col[3];

  if (sun_elev > 0.01f) {
    light_dir[0] = sun_dir_[0];
    light_dir[1] = sun_dir_[1];
    light_dir[2] = sun_dir_[2];
    // Preserve MCLA's live sun chromaticity (golden dawn/dusk vs crisp LA noon) while keeping peak luminance calibrated.
    const float max_c = std::max({sun_col_[0], sun_col_[1], sun_col_[2], 0.05f});
    const float scale = (1.65f * sun_elev * weather_atten) / max_c;
    light_col[0] = std::max(sun_col_[0], 0.0f) * scale;
    light_col[1] = std::max(sun_col_[1], 0.0f) * scale;
    light_col[2] = std::max(sun_col_[2], 0.0f) * scale;
  } else {
    light_dir[0] = moon_dir_[0];
    light_dir[1] = moon_dir_[1];
    light_dir[2] = moon_dir_[2];
    const float max_c = std::max({moon_col_[0], moon_col_[1], moon_col_[2], 0.05f});
    const float scale = (0.38f * moon_vis_ * weather_atten) / max_c;
    light_col[0] = std::max(moon_col_[0], 0.0f) * scale;
    light_col[1] = std::max(moon_col_[1], 0.0f) * scale;
    light_col[2] = std::max(moon_col_[2], 0.0f) * scale;
  }

  out->sun[0] = light_dir[0];
  out->sun[1] = light_dir[1];
  out->sun[2] = light_dir[2];
  out->sun[3] = settings_.ggx_strength;

  out->light[0] = light_col[0];
  out->light[1] = light_col[1];
  out->light[2] = light_col[2];
  out->light[3] = settings_.gtr_gamma;

  out->rain0[0] = settings_.rain_enable ? smooth_rain_ : 0.0f;
  out->rain0[1] = rain_time_s_;
  out->rain0[2] = settings_.rain_running;
  out->rain0[3] = settings_.rain_bump;

  out->rain1[0] = settings_.rain_size;
  out->rain1[1] = settings_.flake_spec;
  out->rain1[2] = settings_.wet_gloss;
  out->rain1[3] = static_cast<float>(settings_.debug_view);
}

}  // namespace mcla::gpu
