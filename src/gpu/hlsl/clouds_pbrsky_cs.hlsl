// MCLA GPU renderer -- Physically Based Sky LUT compute pass (cs_6_0).
//
// Evaluates the Hillaire 2020 Rayleigh + Mie + Ozone atmosphere across a 256x128
// upper-hemisphere panorama LUT (~32k threads, <0.05 ms), calibrated to MCLA's live
// xSkyhat SkyColor / AzimuthColor / AzimuthColorEast anchors.
//   u0 (sky_lut_)       : pre-exposure calibrated PBR sky (sampled by volumetric clouds)
//   u1 (sky_delta_lut_) : (pbr_sky - stock_sky) * hdr_exp * target_exp_bias
//                         (additive delta applied to main HDR sky & dual-paraboloid env map,
//                          preserving MCLA's sun disc, moon, stars, and native 2D clouds!)

#include "bindless_slots.hlsli"
#include "clouds_pbrsky.hlsli"

Texture2D<float4> g_textures[] : register(t0, space0);
Texture3D<float4> g_textures_3d[] : register(t0, space1);
SamplerState g_samplers[] : register(s0, space2);
ByteAddressBuffer g_clouds : register(t0, space3);
#ifdef __spirv__
[[vk::image_format("rgba16f")]] RWTexture2D<float4> g_out0 : register(u0, space4);
[[vk::image_format("rgba16f")]] RWTexture2D<float4> g_out1 : register(u1, space4);
#else
RWTexture2D<float4> g_out0 : register(u0, space4);
RWTexture2D<float4> g_out1 : register(u1, space4);
#endif

struct CloudPush {
  uint4 dim_slots;
  uint4 extra;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<CloudPush> g_push;
#else
ConstantBuffer<CloudPush> g_push : register(b0, space5);
#endif

float4 LoadC(uint offset) { return asfloat(g_clouds.Load4(offset)); }

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
  const uint2 dim = g_push.dim_slots.xy;
  if (tid.x >= dim.x || tid.y >= dim.y) return;

  const float2 uv = (float2(tid.xy) + 0.5f) / float2(dim);
  const float az = (uv.x - 0.5f) * (2.0f * RFX_SKY_PI);
  const float elev_y = (1.0f - uv.y) * (1.0f - uv.y);
  const float r_xz = sqrt(max(1.0f - elev_y * elev_y, 0.0f));
  const float3 d = float3(sin(az) * r_xz, elev_y, -cos(az) * r_xz);

  const float4 sun_d  = LoadC(128u);  // xyz=sun_dir, w=hdr_exposure
  const float4 moon_d = LoadC(160u);  // xyz=moon_dir, w=moon_vis
  const float4 sky_z  = LoadC(192u);  // xyz=SkyColor, w=az_height
  const float4 sky_aw = LoadC(208u);  // xyz=AzimuthColor, w=az_strength
  const float4 sky_ae = LoadC(224u);  // xyz=AzimuthColorEast
  const float4 fog_c  = LoadC(288u);  // w=target_exp_bias
  const float4 w0     = LoadC(304u);  // x,y=Nice, z=Cloudy, w=Stormy
  const float4 w1     = LoadC(320u);  // x=Stormy, y=Foggy, z,w=cloud_motion
  const float4 cam_p  = LoadC(0u);    // y=cam height
  const float4 pbr0   = LoadC(896u);  // x=enable, y=strength, z=palette, w=turbidity
  const float4 pbr1   = LoadC(912u);  // x=rayleigh, y=ozone, z=multiscatter, w=sun_glow
  const float4 pbr2   = LoadC(928u);  // x=hdr_limit, y=steps, z=debug_view, w=unused
  const float4 pbr3   = LoadC(944u);  // x=exposure, y=blue_depth, z=unused, w=unused

  const float3 skyCol = max(sky_z.xyz, 0.0f);
  const float3 azCol  = max(sky_aw.xyz, 0.0f);
  const float3 azEast = max(sky_ae.xyz, 0.0f);
  const float azH     = max(sky_z.w, 0.05f);
  const float azStr   = max(sky_aw.w, 0.0f);

  const float3 stock = rfx_sky_pbr_gradient(d, skyCol, azCol, azEast, azH, azStr);

  if (pbr0.x < 0.5f) {
    g_out0[tid.xy] = float4(stock, 1.0f);
    g_out1[tid.xy] = float4(1.0f, 1.0f, 1.0f, 1.0f);
    return;
  }

  const float3 sun = normalize(sun_d.xyz + float3(1e-6f, 0.0f, 0.0f));
  const int dbg = int(pbr2.z + 0.5f);
  if (dbg == 2 || (dbg == 0 && (pbr0.y <= 0.001f || sun.y <= -0.10f))) {
    g_out0[tid.xy] = float4(stock, 1.0f);
    g_out1[tid.xy] = float4(1.0f, 1.0f, 1.0f, 1.0f);
    return;
  }

  // Weather-aware atmosphere adaptation from MCLA's live smoothed weather weights:
  // Nice = full clear-sky Rayleigh/Mie/blue_depth; Cloudy = softened; Foggy & Stormy = moody
  // desaturated overcast matching MCLA's storm/rain sky palette without sunny blue or white blowout.
  const float cloud_w = saturate(w0.z);
  const float storm_w = saturate(w0.w + w1.x);
  const float fog_w   = saturate(w1.y);
  const float overcast = saturate(cloud_w * 0.35f + fog_w * 0.65f + storm_w * 0.92f);
  const float clear_w  = 1.0f - overcast;
  const float eff_strength = (dbg != 0)
      ? pbr0.y
      : (pbr0.y * saturate(1.0f - storm_w * 0.72f - fog_w * 0.45f - cloud_w * 0.18f));
  const float eff_palette = (dbg != 0) ? pbr0.z : lerp(pbr0.z, 1.0f, overcast);

  RfxSkyParams sp;
  sp.rayleigh = max(pbr1.x, 0.0f) * ((dbg != 0) ? 1.0f : (1.0f - storm_w * 0.55f - fog_w * 0.35f));
  sp.mie      = max(pbr0.w, 0.0f);
  sp.ozone    = max(pbr1.y, 0.0f);
  sp.ms       = max(pbr1.z, 0.0f);
  sp.g        = clamp(pbr1.w, 0.0f, 0.95f) * ((dbg != 0) ? 1.0f : (1.0f - overcast * 0.65f));
  sp.alt      = clamp(cam_p.y, 0.0f, 4000.0f) * 0.001f + 0.01f;
  sp.steps    = int(clamp(pbr2.y, 4.0f, 48.0f) + 0.5f);

  float3 zen, hor;
  rfx_sky_anchors(sun, sp, zen, hor);
  const float3 L = rfx_sky_radiance(d, sun, sp);
  const float3 pbr = rfx_pbr_sky_calibrate(stock, d, sun, L, zen, hor,
                                           skyCol, azCol, azEast, azH, azStr,
                                           eff_strength, eff_palette, 2.0f, dbg);

  // Multiplicative ratio (pbr / stock) with wide physical colour range so Rayleigh, Ozone,
  // Mie turbidity, multiscatter, and sun glow visibly shape the sky without clipping deep blues
  // or flattening the sun aureole, while keeping the horizon band bright and the upper sky
  // balanced so raising exposure doesn't blow out the top while leaving the horizon dim.
  const float stock_lum = max(rfx_sky_lum(stock), 0.025f);
  const float3 safe_stock = max(stock, float3(stock_lum * 0.35f, stock_lum * 0.35f, stock_lum * 0.35f));
  const float3 raw_ratio = pbr / safe_stock;
  const float day_w = smoothstep(-0.08f, 0.12f, sun.y);
  const float noon_w = smoothstep(0.50f, 0.88f, sun.y);
  const float hor_band = 1.0f - smoothstep(0.00f, 0.22f, saturate(d.y));
  const float raw_ratio_lum = max(rfx_sky_lum(raw_ratio), 1e-4f);
  float3 ratio;
  if (dbg != 0) {
    // Debug views (1=Physical colours, 3=Raw model) bypass tight clamping so they display accurately.
    ratio = clamp(raw_ratio, 0.02f, 4.0f);
  } else {
    // Keep the low horizon strip airy in clear weather, and stay moody/grounded in stormy/foggy weather.
    const float min_lum = lerp(lerp(0.62f, lerp(1.02f, 0.96f, noon_w), hor_band * day_w), 0.55f, storm_w);
    float target_lum = max(raw_ratio_lum, min_lum);
    const float soft_knee = lerp(1.15f, 0.95f, storm_w);
    if (target_lum > soft_knee) {
      // Smooth soft-knee shoulder: allows bright Mie sun aureole up to ~1.80x in clear weather without HDR blowout.
      const float over = target_lum - soft_knee;
      const float head = lerp(0.65f, 0.12f, overcast);
      target_lum = soft_knee + (over * head) / (over + head);
    }
    ratio = clamp(raw_ratio * (target_lum / raw_ratio_lum), 0.30f, 2.00f);
  }

  // Luminance-preserving cyan-to-deep-blue shift: deepens cyan sky toward rich cobalt/sapphire blue
  // without dimming the upper sky dome (especially at high noon), leaving warm sunsets and overcast storms untouched.
  // Align twilight fade with MCLA's actual dusk/dawn curve (sun.y = -0.10..+0.04) so PBR sky hands
  // off cleanly to MCLA's native night sky before the moon takes over.
  const float twilight_w = smoothstep(-0.10f, 0.04f, sun.y);
  const float pbr_w = (dbg != 0) ? 1.0f : (saturate(eff_strength) * twilight_w);
  const float3 preview_sky = max(stock * ratio, 0.0f);
  const float blue_dom = saturate((preview_sky.b - preview_sky.r) / max(preview_sky.b, 0.02f));
  const float sky_elev = smoothstep(0.03f, 0.28f, saturate(d.y));
  const float blue_shift = saturate(pbr3.y) * blue_dom * lerp(0.15f, 1.0f, sky_elev) * day_w * pbr_w * clear_w;
  float3 deep_mul = float3(1.0f - 0.34f * blue_shift,
                           1.0f - 0.18f * blue_shift,
                           1.0f + 0.24f * blue_shift);
  const float dm_lum = max(rfx_sky_lum(deep_mul), 0.25f);
  deep_mul /= lerp(1.0f, dm_lum, 0.85f);
  if (dbg == 0) {
    ratio *= deep_mul;
    // Prevent multiplicative tinting between warm orange sunset gradients and cool twilight zenith
    // from ever producing a spurious green peak (G > max(R, B)) in the transition band.
    ratio.g = min(ratio.g, max(ratio.r, ratio.b));
    const float res_r = stock.r * ratio.r;
    const float res_b = stock.b * ratio.b;
    const float res_g_cap = lerp(max(res_r, res_b), 0.5f * (res_r + res_b), 0.10f);
    if (stock.g * ratio.g > res_g_cap && stock.g > 1e-4f) {
      ratio.g = min(ratio.g, max(res_g_cap / stock.g, 0.30f));
    }
    // Gentle horizon lift at low/mid sun in clear weather; suppressed in stormy/foggy weather
    // so rain skies stay dark and overcast rather than blowing out to white.
    const float dim_hor = 1.0f - smoothstep(0.75f, 1.15f, raw_ratio_lum);
    const float hor_lift = lerp(1.0f, lerp(1.18f, 1.04f, noon_w), hor_band * day_w * pbr_w * dim_hor * clear_w);
    const float noon_lift = lerp(1.0f, 1.22f, noon_w * pbr_w * clear_w);
    const float exp_mul = lerp(1.0f, clamp(pbr3.x, 0.10f, 2.0f), pbr_w) * hor_lift * noon_lift;
    ratio = clamp(ratio * exp_mul, 0.05f, 2.40f);
    // Smoothly converge ratio -> 1.0 as twilight fades into MCLA's night sky, or in full storm overcast.
    const float weather_blend = twilight_w * saturate(1.0f - storm_w * 0.72f - fog_w * 0.35f);
    ratio = lerp(float3(1.0f, 1.0f, 1.0f), ratio, weather_blend);
  }
  const float3 sky_ratio = all(isfinite(ratio)) ? ratio : 1.0f.xxx;
  float3 final_ratio = sky_ratio;

  // Protect MCLA's moon disc and soft lunar glow from multiplicative sky tinting during early dusk/dawn.
  const float moon_vis = saturate(moon_d.w);
  if (dbg == 0 && moon_vis > 0.01f && dot(moon_d.xyz, moon_d.xyz) > 0.25f) {
    const float3 moon_dir = normalize(moon_d.xyz);
    const float cos_moon = dot(d, moon_dir);
    const float moon_mask = smoothstep(0.988f, 0.9965f, cos_moon) * smoothstep(0.01f, 0.20f, moon_vis);
    final_ratio = lerp(final_ratio, float3(1.0f, 1.0f, 1.0f), moon_mask);
  }

  // Store the unmasked on-screen PBR sky (stock * sky_ratio) in sky_lut_ for cloud ambient fill,
  // and the moon-protected final_ratio in sky_delta_lut_ for the framebuffer composite.
  g_out0[tid.xy] = float4(max(stock * sky_ratio, 0.0f), 1.0f);
  g_out1[tid.xy] = float4(final_ratio, 1.0f);
}
