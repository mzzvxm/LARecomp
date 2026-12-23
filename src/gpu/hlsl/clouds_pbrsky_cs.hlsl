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
  const float4 sky_z  = LoadC(192u);  // xyz=SkyColor, w=az_height
  const float4 sky_aw = LoadC(208u);  // xyz=AzimuthColor, w=az_strength
  const float4 sky_ae = LoadC(224u);  // xyz=AzimuthColorEast
  const float4 fog_c  = LoadC(288u);  // w=target_exp_bias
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
  if (dbg == 2 || (dbg == 0 && (pbr0.y <= 0.001f || sun.y <= -0.25f))) {
    g_out0[tid.xy] = float4(stock, 1.0f);
    g_out1[tid.xy] = float4(1.0f, 1.0f, 1.0f, 1.0f);
    return;
  }

  RfxSkyParams sp;
  sp.rayleigh = max(pbr1.x, 0.0f);
  sp.mie      = max(pbr0.w, 0.0f);
  sp.ozone    = max(pbr1.y, 0.0f);
  sp.ms       = max(pbr1.z, 0.0f);
  sp.g        = clamp(pbr1.w, 0.0f, 0.95f);
  sp.alt      = clamp(cam_p.y, 0.0f, 4000.0f) * 0.001f + 0.01f;
  sp.steps    = int(clamp(pbr2.y, 4.0f, 48.0f) + 0.5f);

  float3 zen, hor;
  rfx_sky_anchors(sun, sp, zen, hor);
  const float3 L = rfx_sky_radiance(d, sun, sp);
  const float3 pbr = rfx_pbr_sky_calibrate(stock, d, sun, L, zen, hor,
                                           skyCol, azCol, azEast, azH, azStr,
                                           pbr0.y, pbr0.z, 2.0f, dbg);

  // Multiplicative ratio (pbr / stock) with wide physical colour range so Rayleigh, Ozone,
  // Mie turbidity, multiscatter, and sun glow visibly shape the sky without clipping deep blues
  // or flattening the sun aureole. Accounts for MCLA's live HDRExposure and low-sun dawn/dusk
  // grazing so golden-hour Mie glow stays rich without over-brightening MCLA's HDR pipeline.
  const float stock_lum = max(rfx_sky_lum(stock), 0.025f);
  const float3 safe_stock = max(stock, float3(stock_lum * 0.35f, stock_lum * 0.35f, stock_lum * 0.35f));
  const float3 raw_ratio = pbr / safe_stock;
  const float day_w = smoothstep(-0.08f, 0.12f, sun.y);
  const float high_day = smoothstep(0.08f, 0.28f, sun.y);
  const float grazing = (1.0f - smoothstep(0.02f, 0.25f, sun.y)) * smoothstep(-0.22f, -0.04f, sun.y);
  const float hor_band = 1.0f - smoothstep(0.00f, 0.12f, saturate(d.y));
  const float hdr_exp = max(sun_d.w, 0.001f);
  // MCLA boosts HDRExposure during dawn/dusk (~1.3-2.5 vs ~0.80 midday); gently damp PBR sky
  // gain when MCLA's own exposure is elevated so twilight sky never clips the tonemapper.
  const float hdr_damp = clamp(rsqrt(max(hdr_exp / 0.85f, 1.0f)), 0.65f, 1.0f);
  float3 ratio;
  if (dbg != 0) {
    // Debug views (1=Physical colours, 3=Raw model) bypass tight clamping so they display accurately.
    ratio = clamp(raw_ratio, 0.02f, 4.0f);
  } else {
    const float ratio_lum = max(rfx_sky_lum(raw_ratio), 1e-4f);
    // Keep the midday horizon strip bright and airy without lifting already-bright dawn/dusk horizons.
    const float min_lum = lerp(0.55f, 1.05f, hor_band * high_day);
    float target_lum = max(ratio_lum, min_lum);
    const float knee_start = lerp(1.12f, 0.90f, grazing);
    const float knee_span = lerp(0.63f, 0.25f, grazing);
    if (target_lum > knee_start) {
      // Smooth soft-knee shoulder: generous midday sun aureole, controlled golden-hour glow at dawn/dusk.
      const float over = target_lum - knee_start;
      target_lum = knee_start + (over * knee_span) / (over + knee_span);
    }
    ratio = clamp(raw_ratio * (target_lum / ratio_lum), 0.25f, 2.00f);
  }

  // Cyan-to-deep-blue shift: attenuates cyan green/red cast in blue-dominant daytime sky while
  // leaving warm golden-hour / sunset oranges and reds completely untouched. Starts right above
  // the short horizon band (d.y ~0.02..0.16) so the upper sky blue reaches cleanly down to it.
  const float pbr_w = (dbg != 0) ? 1.0f : (saturate(pbr0.y) * smoothstep(-0.25f, -0.08f, sun.y));
  const float3 preview_sky = max(stock * ratio, 0.0f);
  const float blue_dom = saturate((preview_sky.b - preview_sky.r) / max(preview_sky.b, 0.02f));
  const float sky_elev = smoothstep(0.02f, 0.16f, saturate(d.y));
  const float blue_shift = saturate(pbr3.y) * blue_dom * lerp(0.15f, 1.0f, sky_elev) * day_w * pbr_w;
  const float3 deep_mul = float3(1.0f - 0.38f * blue_shift,
                                 1.0f - 0.26f * blue_shift,
                                 1.0f + 0.16f * blue_shift);
  if (dbg == 0) {
    ratio *= deep_mul;
    // Midday-only horizon lift + live exposure + dawn/dusk HDR exposure damping.
    const float hor_lift = lerp(1.0f, 1.28f, hor_band * high_day * pbr_w);
    const float dusk_trim = lerp(1.0f, hdr_damp * 0.92f, grazing * pbr_w);
    const float exp_mul = lerp(1.0f, clamp(pbr3.x, 0.10f, 2.0f), pbr_w) * hor_lift * dusk_trim;
    ratio = clamp(ratio * exp_mul, 0.05f, 2.40f);
  }
  const float3 final_ratio = all(isfinite(ratio)) ? ratio : 1.0f.xxx;

  // Store the exact on-screen PBR sky (stock * final_ratio) in sky_lut_ so volumetric clouds'
  // ambient sky fill and aerial perspective match the dimmed, deep-blue PBR sky 1:1.
  g_out0[tid.xy] = float4(max(stock * final_ratio, 0.0f), 1.0f);
  g_out1[tid.xy] = float4(final_ratio, 1.0f);
}
