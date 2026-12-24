// MCLA GPU renderer -- Parallax Occlusion Mapping (see pom.h).

#include "pom.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "car_dump_rules.h"
#include "draw_decode.h"
#include "settings/larecomp_settings.h"
#include "temporal_math.h"

namespace mcla::gpu {

namespace pom {
namespace {

class PomSettingsOwner final : public rex::SettingOwner {
 public:
  PomSettingsOwner() : SettingOwner("larecomp") { larecomp::settings::RegisterExtraOwner(*this); }

  REX_SETTING(bool, mcla_gpu_pom, true,
              "Enable Parallax Occlusion Mapping (POM) on MCLA roads, sidewalks/pavements, ground, and terrain. Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_road_depth, 0.024,
              "Road & tunnel/river road POM relief depth in texture-space units (0.0 to 0.12). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_sidewalk_depth, 0.028,
              "Sidewalk, pavement, and ground grime POM relief depth (0.0 to 0.12). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_terrain_depth, 0.038,
              "Terrain 3-layer splat POM relief depth (0.0 to 0.15). Live.");

  REX_SETTING(rex::i32, mcla_gpu_pom_road_source, 5,
              "Road POM height source A/B: 0=DiffLum, 1=InvDiffLum, 2=HighPass, 3=InvHighPass, 4=Spec/HeightMap, 5=Hybrid Raised Tarmac. Live.");
  REX_SETTING(rex::i32, mcla_gpu_pom_sidewalk_source, 2,
              "Sidewalk/Ground POM height source A/B: 0=DiffLum, 1=InvDiffLum, 2=HighPass, 3=InvHighPass, 4=Spec/HeightMap, 5=Hybrid Raised Tarmac. Live.");
  REX_SETTING(rex::i32, mcla_gpu_pom_terrain_source, 0,
              "Terrain POM height source A/B: 0=DiffLum, 1=InvDiffLum, 2=HighPass, 3=InvHighPass, 4=Spec/HeightMap, 5=Hybrid Raised Tarmac. Live.");

  REX_SETTING(rex::f64, mcla_gpu_pom_highpass_gain, 1.60,
              "High-pass luminance contrast gain for modes 2, 3, and 5 (0.2 to 5.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_highpass_lod, 3.50,
              "Low-frequency reference mip level for high-pass height extraction (1.0 to 6.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_smoothing, 0.50,
              "Mip bias for POM height samples to reduce noise/aliasing (0.0 to 3.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_tarmac_boost, 0.35,
              "Raised height boost for black tarmac repairs & tar strips in Hybrid mode 5 (0.0 to 1.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_puddle_flatten, 0.85,
              "How strongly wet road puddles flatten POM relief so puddle reflections stay smooth (0.0 to 1.0). Live.");

  REX_SETTING(rex::i32, mcla_gpu_pom_max_steps, 16,
              "Maximum POM raymarch steps at grazing angles (4 to 32). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_grazing, 0.18,
              "Grazing-angle floor on view Z to prevent UV stretch on flat horizon roads (0.05 to 0.50). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_fade_start, 12.0,
              "Distance in metres where POM begins fading out smoothly (2.0 to 80.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_fade_end, 40.0,
              "Distance in metres where POM finishes fading out (5.0 to 120.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_shadow, 0.65,
              "Directional sun/moon self-shadowing & micro-cavity depth strength (0.0 to 1.0). Live.");
  REX_SETTING(rex::f64, mcla_gpu_pom_shadow_fade_end, 24.0,
              "Distance in metres where POM self-shadowing finishes fading out (4.0 to 80.0). Live.");

  REX_SETTING(rex::i32, mcla_gpu_pom_debug, 0,
              "POM debug view: 0=Off, 1=Height Field, 2=UV Offset, 3=Steps, 4=Dist Fade, 5=Shadow, 6=Split-Screen A/B. Live.");
};

PomSettingsOwner& Owner() {
  static PomSettingsOwner* owner = new PomSettingsOwner();
  return *owner;
}

[[maybe_unused]] const PomSettingsOwner& g_pom_settings_registered = Owner();

}  // namespace

void RegisterSettings() { (void)Owner(); }

SettingsSnapshot ReadSettings() {
  PomSettingsOwner& o = Owner();
  SettingsSnapshot s;
  s.enable = o.mcla_gpu_pom.Get();
  s.road_depth = std::clamp(static_cast<float>(o.mcla_gpu_pom_road_depth.Get()), 0.0f, 0.12f);
  s.sidewalk_depth = std::clamp(static_cast<float>(o.mcla_gpu_pom_sidewalk_depth.Get()), 0.0f, 0.12f);
  s.terrain_depth = std::clamp(static_cast<float>(o.mcla_gpu_pom_terrain_depth.Get()), 0.0f, 0.15f);

  s.road_source = std::clamp(o.mcla_gpu_pom_road_source.Get(), 0, 5);
  s.sidewalk_source = std::clamp(o.mcla_gpu_pom_sidewalk_source.Get(), 0, 5);
  s.terrain_source = std::clamp(o.mcla_gpu_pom_terrain_source.Get(), 0, 5);

  s.highpass_gain = std::clamp(static_cast<float>(o.mcla_gpu_pom_highpass_gain.Get()), 0.2f, 5.0f);
  s.highpass_lod = std::clamp(static_cast<float>(o.mcla_gpu_pom_highpass_lod.Get()), 1.0f, 6.0f);
  s.smoothing = std::clamp(static_cast<float>(o.mcla_gpu_pom_smoothing.Get()), 0.0f, 3.0f);
  s.tarmac_boost = std::clamp(static_cast<float>(o.mcla_gpu_pom_tarmac_boost.Get()), 0.0f, 1.0f);
  s.puddle_flatten = std::clamp(static_cast<float>(o.mcla_gpu_pom_puddle_flatten.Get()), 0.0f, 1.0f);

  s.max_steps = std::clamp(o.mcla_gpu_pom_max_steps.Get(), 4, 32);
  s.grazing_limit = std::clamp(static_cast<float>(o.mcla_gpu_pom_grazing.Get()), 0.05f, 0.50f);
  s.fade_start = std::clamp(static_cast<float>(o.mcla_gpu_pom_fade_start.Get()), 2.0f, 80.0f);
  s.fade_end = std::clamp(static_cast<float>(o.mcla_gpu_pom_fade_end.Get()), s.fade_start + 1.0f, 120.0f);
  s.shadow_strength = std::clamp(static_cast<float>(o.mcla_gpu_pom_shadow.Get()), 0.0f, 1.0f);
  s.shadow_fade_end = std::clamp(static_cast<float>(o.mcla_gpu_pom_shadow_fade_end.Get()), 4.0f, 80.0f);

  s.debug_view = std::clamp(o.mcla_gpu_pom_debug.Get(), 0, 6);
  return s;
}

bool VariantSelected() { return Owner().mcla_gpu_pom.Get(); }

PomConstants OffConstants() {
  PomConstants c;
  c.sun_dir[1] = 1.0f;
  c.params1[0] = 4.0f;
  c.params1[1] = 0.2f;
  return c;
}

}  // namespace pom

namespace {

struct SkyMapEntry {
  uint64_t ps_id;
  uint8_t sun_dir;
  uint8_t moon_pos;
  uint8_t moon_vis;
};

constexpr SkyMapEntry kSkyMaps[] = {
    {0xC7D5174E04D352E4ull, 65, 0, 0},
    {0x37BB7CE96694769Eull, 65, 0, 0},
    {0x45484886A2840899ull, 65, 82, 79},
    {0xD3B9FE4A90C0EF08ull, 65, 0, 0},
    {0xCE703509D1285287ull, 65, 83, 80},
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

// Double-precision 4x4 matrix inversion (Gauss-Jordan with partial pivoting).
bool Invert4x4(const temporal::Mat4& src, temporal::Mat4* dst) {
  double a[4][8];
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      a[r][c] = src.m[r][c];
      a[r][c + 4] = (r == c) ? 1.0 : 0.0;
    }
  }
  for (int col = 0; col < 4; ++col) {
    int pivot = col;
    double best = std::abs(a[col][col]);
    for (int r = col + 1; r < 4; ++r) {
      const double v = std::abs(a[r][col]);
      if (v > best) {
        best = v;
        pivot = r;
      }
    }
    if (!std::isfinite(best) || best < 1e-12) return false;
    if (pivot != col) {
      for (int c = 0; c < 8; ++c) std::swap(a[col][c], a[pivot][c]);
    }
    const double inv_p = 1.0 / a[col][col];
    for (int c = 0; c < 8; ++c) a[col][c] *= inv_p;
    for (int r = 0; r < 4; ++r) {
      if (r == col) continue;
      const double f = a[r][col];
      if (f == 0.0) continue;
      for (int c = 0; c < 8; ++c) a[r][c] -= f * a[col][c];
    }
  }
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      if (!std::isfinite(a[r][c + 4])) return false;
      dst->m[r][c] = a[r][c + 4];
    }
  }
  return true;
}

}  // namespace

PomState::PomState() { pom::RegisterSettings(); }

void PomState::BeginFrame() { settings_ = pom::ReadSettings(); }

void PomState::OnMainDraw(const ConstantBanks::Banks& banks, uint64_t ps_identity) {
  if (!settings_.enable) return;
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
    }
  }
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
    moon_vis_ = (sun_dir_[1] < 0.02f) ? 1.0f : 0.0f;
  }
}

void PomState::FillConstants(const ConstantBanks::Banks& banks,
                             const plume::RenderViewport& viewport, const float pos_scale[3],
                             const float pos_offset[3], pom::PomConstants* out) {
  if (!out) return;
  if (!settings_.enable || viewport.width <= 1.0f || viewport.height <= 1.0f ||
      banks.vs.size() < 16 * 16) {
    *out = pom::OffConstants();
    return;
  }

  // Build camera-relative NDC->world inverse matrix in double precision:
  //   gWorld = VS c0..c3, gWorldViewProj = VS c8..c11, gViewInverse(3) = VS c15.xyz.
  const temporal::Mat4 world = car_dump::BankMatrix(banks.vs.data(), car_dump::kWorldRegister);
  const temporal::Mat4 wvp = car_dump::BankMatrix(banks.vs.data(), car_dump::kWvpRegister);
  float cam[3] = {};
  if (!temporal::Finite(world) || !temporal::Finite(wvp) || !ReadF3(banks.vs.data(), 15, cam)) {
    *out = pom::OffConstants();
    return;
  }
  temporal::Mat4 inv_world;
  if (!Invert4x4(world, &inv_world)) {
    *out = pom::OffConstants();
    return;
  }
  // Row-vector ViewProj: clip = [worldPos, 1] * vp
  const temporal::Mat4 vp = temporal::Mul(inv_world, wvp);

  // Fold SharedConstants pos_scale / pos_offset (viewport NDC transform + ultrawide + TAA/DLSS jitter).
  temporal::Mat4 vp_ndc{};
  for (int r = 0; r < 4; ++r) {
    const double cx = vp.m[r][0], cy = vp.m[r][1], cz = vp.m[r][2], cw = vp.m[r][3];
    vp_ndc.m[r][0] = cx * double(pos_scale[0]) + cw * double(pos_offset[0]);
    vp_ndc.m[r][1] = cy * double(pos_scale[1]) + cw * double(pos_offset[1]);
    vp_ndc.m[r][2] = cz * double(pos_scale[2]) + cw * double(pos_offset[2]);
    vp_ndc.m[r][3] = cw;
  }

  // Shift origin to camera position (worldRel = worldPos - camPos) for full float32 precision anywhere in LA.
  temporal::Mat4 vp_cam = vp_ndc;
  for (int c = 0; c < 4; ++c) {
    vp_cam.m[3][c] = double(cam[0]) * vp_ndc.m[0][c] + double(cam[1]) * vp_ndc.m[1][c] +
                     double(cam[2]) * vp_ndc.m[2][c] + vp_ndc.m[3][c];
  }

  temporal::Mat4 inv_vp_cam;
  if (!Invert4x4(vp_cam, &inv_vp_cam)) {
    *out = pom::OffConstants();
    return;
  }

  // Store transposed so HLSL can compute dot(float4(ndc, 1), inv_vpK) for camToPos component K.
  for (int r = 0; r < 4; ++r) {
    out->inv_vp0[r] = float(inv_vp_cam.m[r][0]);
    out->inv_vp1[r] = float(inv_vp_cam.m[r][1]);
    out->inv_vp2[r] = float(inv_vp_cam.m[r][2]);
    out->inv_vp3[r] = float(inv_vp_cam.m[r][3]);
  }

  out->vp_inv[0] = viewport.x;
  out->vp_inv[1] = viewport.y;
  out->vp_inv[2] = 1.0f / viewport.width;
  out->vp_inv[3] = 1.0f / viewport.height;

  out->cam_pos[0] = cam[0];
  out->cam_pos[1] = cam[1];
  out->cam_pos[2] = cam[2];
  out->cam_pos[3] = settings_.road_depth;

  // Choose active celestial light: sun by day, moon at night so POM self-shadowing works 24/7.
  const bool use_moon = (sun_dir_[1] < 0.02f);
  const float* ldir = use_moon ? moon_dir_ : sun_dir_;
  out->sun_dir[0] = ldir[0];
  out->sun_dir[1] = ldir[1];
  out->sun_dir[2] = ldir[2];
  out->sun_dir[3] = settings_.shadow_strength;

  out->params0[0] = float(settings_.road_source);
  out->params0[1] = float(settings_.sidewalk_source);
  out->params0[2] = float(settings_.terrain_source);
  out->params0[3] = settings_.smoothing;

  out->params1[0] = float(settings_.max_steps);
  out->params1[1] = settings_.grazing_limit;
  out->params1[2] = settings_.fade_start;
  out->params1[3] = settings_.fade_end;

  out->params2[0] = settings_.tarmac_boost;
  out->params2[1] = settings_.puddle_flatten;
  out->params2[2] = settings_.shadow_fade_end;
  out->params2[3] = float(settings_.debug_view);

  out->params3[0] = settings_.sidewalk_depth;
  out->params3[1] = settings_.terrain_depth;
  out->params3[2] = settings_.highpass_gain;
  out->params3[3] = settings_.highpass_lod;
}

}  // namespace mcla::gpu
