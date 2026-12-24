// MCLA GPU renderer -- Physically Based Sky (ported from RealityFX RDR1 rdr1_pbrsky.hlsli).
//
// Earth-like Rayleigh, aerosol (Mie) and ozone layers with Hillaire 2020 constants,
// closed-form Chapman sun transmittance with Earth shadow, and approximate multiple scattering.
// Calibrated to MCLA's live xSkyhat zenith (SkyColor) and horizon ring (AzimuthColor /
// AzimuthColorEast) so it preserves MCLA's timecycle palette while making the sun's aureole,
// horizon brightening, twilight, and Earth shadow physically based.
//
// Directions here are MCLA/RDR1 world sky space: Y up.

#ifndef MCLA_GPU_CLOUDS_PBRSKY_HLSLI
#define MCLA_GPU_CLOUDS_PBRSKY_HLSLI

static const float  RFX_SKY_PI           = 3.14159265f;
static const float  RFX_SKY_R_GROUND     = 6360.0f;                                   // km
static const float  RFX_SKY_R_TOP        = 6460.0f;                                   // km
static const float3 RFX_SKY_RAYLEIGH     = float3(5.802e-3f, 13.558e-3f, 33.1e-3f);   // km^-1
static const float  RFX_SKY_RAYLEIGH_H   = 8.0f;
static const float  RFX_SKY_MIE_SCAT     = 3.996e-3f;
static const float  RFX_SKY_MIE_ABS      = 4.40e-3f;
static const float  RFX_SKY_MIE_H        = 1.2f;
static const float3 RFX_SKY_OZONE        = float3(0.650e-3f, 1.881e-3f, 0.085e-3f);
static const float  RFX_SKY_OZONE_CENTRE = 25.0f;
static const float  RFX_SKY_OZONE_WIDTH  = 15.0f;

struct RfxSkyParams {
  float rayleigh;
  float mie;
  float ozone;
  float ms;
  float g;
  float alt;
  int   steps;
};

float rfx_sky_sphere_far(float3 o, float3 d, float r) {
  const float b = dot(o, d);
  const float c = dot(o, o) - r * r;
  const float h = b * b - c;
  return (h < 0.0f) ? -1.0f : (-b + sqrt(h));
}

float rfx_sky_ground_hit(float3 o, float3 d) {
  const float b = dot(o, d);
  const float c = dot(o, o) - RFX_SKY_R_GROUND * RFX_SKY_R_GROUND;
  const float h = b * b - c;
  const float t = -b - sqrt(max(h, 0.0f));
  return (h < 0.0f || t < 0.0f) ? -1.0f : t;
}

void rfx_sky_density(float h, RfxSkyParams p, out float rR, out float rM, out float rO) {
  h = max(h, 0.0f);
  rR = exp(-h / RFX_SKY_RAYLEIGH_H) * p.rayleigh;
  rM = exp(-h / RFX_SKY_MIE_H) * p.mie;
  // Couple Ozone Chappuis absorption when Rayleigh is boosted > 1.0 so twilight stays blue instead of green.
  const float eff_ozone = p.ozone * max(p.rayleigh, 1.0f);
  rO = max(0.0f, 1.0f - abs(h - RFX_SKY_OZONE_CENTRE) / RFX_SKY_OZONE_WIDTH) * eff_ozone;
}

float rfx_sky_erfcx(float y) {
  return 1.0f / (1.7724539f * (0.6564804f * y + 0.3435196f * sqrt(y * y + 2.6974111f)));
}

float rfx_sky_column(float r, float mu, float H) {
  const float X = r / H;
  const float c = sqrt(0.5f * RFX_SKY_PI * X);
  const float up = exp(-(r - RFX_SKY_R_GROUND) / H) * c * rfx_sky_erfcx(sqrt(0.5f * X) * abs(mu));
  if (mu >= 0.0f) return H * up;
  const float x0 = X * sqrt(max(1.0f - mu * mu, 0.0f));
  return H * max(2.0f * sqrt(0.5f * RFX_SKY_PI * x0) * exp(RFX_SKY_R_GROUND / H - x0) - up, 0.0f);
}

float rfx_sky_ozone_above(float h) {
  if (h < 10.0f) return 15.0f;
  if (h < 25.0f) { const float u = h - 10.0f; return 15.0f - u * u * (1.0f / 30.0f); }
  if (h < 40.0f) { const float u = 40.0f - h; return u * u * (1.0f / 30.0f); }
  return 0.0f;
}

float3 rfx_sky_transmittance(float3 o, float3 d, RfxSkyParams p) {
  const float b = dot(o, d);
  const float c = dot(o, o);
  const float hG = b * b - (c - RFX_SKY_R_GROUND * RFX_SKY_R_GROUND);
  if (hG >= 0.0f && -b - sqrt(hG) > 0.0f) {
    return float3(0.0f, 0.0f, 0.0f);
  }
  const float r = sqrt(c);
  const float mu = b / r;
  const float h = max(r - RFX_SKY_R_GROUND, 0.0f);
  const float ray_ext = min(p.rayleigh, 1.0f + 0.25f * max(p.rayleigh - 1.0f, 0.0f));
  const float eff_ozone = p.ozone * max(p.rayleigh, 1.0f);
  const float cR = rfx_sky_column(r, mu, RFX_SKY_RAYLEIGH_H) * ray_ext;
  const float cM = rfx_sky_column(r, mu, RFX_SKY_MIE_H) * p.mie;
  const float bb = r * sqrt(max(1.0f - mu * mu, 0.0f));
  const float q = bb / max((mu >= 0.0f) ? r : bb, RFX_SKY_R_GROUND + RFX_SKY_OZONE_CENTRE);
  const float slant = rsqrt(max(1.0f - q * q, 0.0f) + 0.0025f);
  const float col = (mu >= 0.0f)
                        ? rfx_sky_ozone_above(h)
                        : 2.0f * rfx_sky_ozone_above(max(bb - RFX_SKY_R_GROUND, 0.0f)) - rfx_sky_ozone_above(h);
  const float cO = max(col, 0.0f) * slant * eff_ozone;
  return exp(-(RFX_SKY_RAYLEIGH * cR + (RFX_SKY_MIE_SCAT + RFX_SKY_MIE_ABS) * cM + RFX_SKY_OZONE * cO));
}

float rfx_sky_phase_rayleigh(float mu) {
  const float gamma = 0.0145f;
  return ((3.0f / (16.0f * RFX_SKY_PI)) / (1.0f + 2.0f * gamma)) *
         (1.0f + 3.0f * gamma + (1.0f - gamma) * (mu * mu));
}

float rfx_sky_phase_mie(float mu, float g) {
  const float g2 = g * g;
  const float den = pow(max(1.0f + g2 - 2.0f * g * mu, 1e-3f), 1.5f);
  return min((1.0f - g2) / (4.0f * RFX_SKY_PI * den), 0.55f);
}

void rfx_sky_integrals(float3 d, float3 sun, RfxSkyParams p, out float3 IR, out float3 IM, out float3 IMS) {
  IR = float3(0.0f, 0.0f, 0.0f);
  IM = float3(0.0f, 0.0f, 0.0f);
  IMS = float3(0.0f, 0.0f, 0.0f);
  d = normalize(float3(d.x, max(d.y, 0.022f), d.z));
  const float3 o = float3(0.0f, RFX_SKY_R_GROUND + max(p.alt, 0.001f), 0.0f);

  float tMax = rfx_sky_sphere_far(o, d, RFX_SKY_R_TOP);
  const float tG = rfx_sky_ground_hit(o, d);
  tMax = (tG > 0.0f) ? min(tMax, tG) : tMax;
  if (tMax <= 0.0f) return;

  float3 T = float3(1.0f, 1.0f, 1.0f);
  const int n = clamp(p.steps, 4, 48);
  float tPrev = 0.0f;
  [loop] for (int i = 0; i < n; ++i) {
    const float f = float(i + 1) / float(n);
    const float tEnd = tMax * f * f;
    const float dt = tEnd - tPrev;
    const float t = tPrev + 0.5f * dt;
    tPrev = tEnd;

    const float3 x = o + d * t;
    const float r = length(x);
    const float h = r - RFX_SKY_R_GROUND;
    float rR, rM, rO;
    rfx_sky_density(h, p, rR, rM, rO);
    const float3 sR = RFX_SKY_RAYLEIGH * rR;
    const float sM = RFX_SKY_MIE_SCAT * rM;
    const float3 ext = sR + (RFX_SKY_MIE_SCAT + RFX_SKY_MIE_ABS) * rM + RFX_SKY_OZONE * rO;

    const float3 up = x / r;
    const float3 Tsun = rfx_sky_transmittance(x, sun, p);
    const float3 msDir = normalize(sun + up * 0.35f);
    const float3 Tms = rfx_sky_transmittance(x, msDir, p);
    const float3 ms = (sR + sM) * Tms * (p.ms * 0.35f / (4.0f * RFX_SKY_PI));

    const float3 Tstep = exp(-ext * dt);
    const float3 k = T * (1.0f - Tstep) / max(ext, float3(1e-7f, 1e-7f, 1e-7f));
    IR += k * sR * Tsun;
    IM += k * (sM * Tsun);
    IMS += k * ms;
    T *= Tstep;
  }
}

float3 rfx_sky_radiance(float3 d, float3 sun, RfxSkyParams p) {
  float3 IR, IM, IMS;
  rfx_sky_integrals(d, sun, p, IR, IM, IMS);
  const float mu = clamp(dot(d, sun), -1.0f, 1.0f);
  return rfx_sky_phase_rayleigh(mu) * IR + rfx_sky_phase_mie(mu, p.g) * IM + IMS;
}

float rfx_sky_lum(float3 c) { return dot(c, float3(0.2126f, 0.7152f, 0.0722f)); }

float3 rfx_sky_pbr_shoulder(float3 color, float limit) {
  const float peak = max(color.r, max(color.g, color.b));
  const float knee = 0.65f * limit;
  if (peak <= knee) return color;
  const float span = max(limit - knee, 1e-4f);
  const float over = peak - knee;
  return color * ((knee + span * (over / (over + span))) / max(peak, 1e-6f));
}

float3 rfx_sky_pbr_gradient(float3 d, float3 skyCol, float3 azCol, float3 azEast, float azH, float azStr) {
  const float azimuthBlend = d.x * 0.5f + 0.5f;
  const float linearGrad = azStr * (1.0f - saturate(azH * d.y));
  const float expGrad = pow(saturate(linearGrad), 2.2f);
  return max(((azEast - skyCol) + ((azCol - azEast) * azimuthBlend)) * expGrad + skyCol, 0.0f);
}

void rfx_sky_anchors(float3 sun, RfxSkyParams p, out float3 zen, out float3 hor) {
  p.steps = min(p.steps, 8);
  zen = rfx_sky_radiance(float3(0.0f, 1.0f, 0.0f), sun, p);
  const float2 alongSun = dot(sun.xz, sun.xz) > 1e-6f ? normalize(sun.xz) : float2(1.0f, 0.0f);
  const float2 acrossSun = float2(-alongSun.y, alongSun.x);
  float3 acc = float3(0.0f, 0.0f, 0.0f);
  [unroll] for (int i = 0; i < 6; ++i) {
    const float a = (float(i) + 0.5f) * (2.0f * RFX_SKY_PI / 6.0f);
    const float2 horizon = alongSun * cos(a) + acrossSun * sin(a);
    acc += rfx_sky_radiance(normalize(float3(horizon.x, 0.03f, horizon.y)), sun, p);
  }
  hor = acc * (1.0f / 6.0f);
}

float3 rfx_pbr_sky_calibrate(
    float3 stock, float3 d, float3 sun, float3 L,
    float3 zenAnchor, float3 horAnchor,
    float3 skyCol, float3 azCol, float3 azEast, float azH, float azStr,
    float strength, float palette, float hdr_limit, int debug_view) {
  if (debug_view == 2) return stock;
  const float3 hd = normalize(float3(d.x, 0.0f, d.z) + float3(1e-6f, 0.0f, 0.0f));
  const float3 rdrZen = max(skyCol, 0.0f);
  const float3 rdrHor = rfx_sky_pbr_gradient(hd, skyCol, azCol, azEast, azH, azStr);
  const float3 zen = max(zenAnchor, float3(1e-8f, 1e-8f, 1e-8f));
  const float3 hor = max(horAnchor, float3(1e-8f, 1e-8f, 1e-8f));

  const float zenLum = max(rfx_sky_lum(zen), 1e-8f);
  const float horLum = max(rfx_sky_lum(hor), 1e-8f);
  const float gzL = rfx_sky_lum(rdrZen) / zenLum;
  const float ghL = rfx_sky_lum(rdrHor) / horLum;
  const float3 gz = rdrZen / max(zen, 0.10f * zenLum);
  const float3 gh = rdrHor / max(hor, 0.10f * horLum);

  const float hw = smoothstep(0.00f, 0.24f, saturate(d.y));
  const float3 gRGB = lerp(gh, gz, hw);
  const float gLum = lerp(ghL, gzL, hw);
  float3 pbr = L * lerp(gLum, gRGB, saturate(palette));

  if (debug_view == 1) pbr = L * gLum;
  if (debug_view == 3) pbr = L * (1.0f / max(rfx_sky_lum(zen), 1e-8f)) * 0.25f;

  // Real atmosphere has a deep zenith at low/mid sun and a luminous, sun-lit zenith at high noon.
  const float noon_w = smoothstep(0.50f, 0.88f, sun.y);
  const float zen_floor = lerp(0.84f, 1.02f, noon_w);
  const float zenithDepth = lerp(1.0f, zen_floor, smoothstep(0.12f, 0.65f, saturate(d.y)));
  pbr = max(pbr, 0.0f) * zenithDepth;
  pbr = rfx_sky_pbr_shoulder(pbr, max(hdr_limit, 1.0f));

  // MCLA transitions from dusk into moonlit night around sun.y = -0.10..+0.04 (moon is already >50% at -0.04).
  float w = saturate(strength) * smoothstep(-0.10f, 0.04f, sun.y);
  w *= smoothstep(-0.045f, 0.0f, d.y);
  if (debug_view != 0) w = 1.0f;
  return lerp(stock, pbr, w);
}

#endif  // MCLA_GPU_CLOUDS_PBRSKY_HLSLI
