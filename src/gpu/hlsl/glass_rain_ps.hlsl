// MCLA GPU renderer -- post-cloud / post-mirror window raindrop replay, pixel stage (glass_rain.h).
//
// Renders organic, anti-tiling 2-octave circular water beads + running streaks on windshields and
// side windows with Mikkelsen (2020) surface-gradient normal perturbation, glassy refractive meniscus
// shading, Fresnel sky/environment reflection, and GTR/GGX sun/moon/point-light specular.

#ifdef __spirv__
struct DrawAddress { uint64_t address; };
[[vk::push_constant]] ConstantBuffer<DrawAddress> g_address;
#endif

struct GlassRainDraw {
  float4 clip_row0;
  float4 clip_row1;
  float4 clip_row2;
  float4 clip_row3;
  float4 world_row0;
  float4 world_row1;
  float4 world_row2;
  float4 obj_row0;
  float4 obj_row1;
  float4 obj_row2;
  float4 cam_pos;   // xyz = camera world pos, w = invColorExpBias
  float4 sun;       // xyz = active light dir, w = ggx_strength
  float4 light;     // xyz = active linear light radiance, w = gtr_gamma
  float4 rain0;     // x = rain_amount, y = rain_time_s, z = rain_running, w = rain_window_bump
  float4 rain1;     // x = rain_size, y = rain_window_density, z = is_interior, w = debug_view
  float4 pt0_pos;   // xyz = dynamic point light 0 pos, w = invRange
  float4 pt0_col;   // xyz = dynamic point light 0 radiance, w = unused
  float4 pt1_pos;   // xyz = dynamic point light 1 pos, w = invRange
  float4 pt1_col;   // xyz = dynamic point light 1 radiance, w = unused
};

#ifdef __spirv__
#define g_draw vk::RawBufferLoad<GlassRainDraw>(g_address.address, 16)
#else
ConstantBuffer<GlassRainDraw> g_draw : register(b0, space4);
#endif

struct GlassRainVaryings {
  float4 position : SV_Position;
  float3 world_pos : TEXCOORD0;
  float3 obj_pos : TEXCOORD1;
};

static const float kPi                  = 3.14159265f;
static const float kRfxVRainTile        = 3.0f;
static const float kRfxVRainPlaneCull   = 0.01f;
static const float kRfxVRainStaticJit   = 0.40f;
static const float kRfxVRainStaticRad   = 0.30f;
static const float kRfxVRainAbsorb      = 0.75f;
static const float kRfxVRainMerge       = 0.40f;
static const float kRfxVRainTrailLen    = 1.20f;
static const float kRfxVRainTrailWidth  = 0.90f;
static const float kRfxVRainWiggle      = 1.00f;
static const float kRfxVRainSpawnRand   = 1.00f;
static const float kRfxVRainSpeckleFreq = 60.0f;
static const float kRfxVRainWiggleFreq  = 20.0f;
static const float kRfxVRainOffsetFreq  = 10.0f;
static const float kRfxVRainEdgeSoft    = 0.05f;
static const float kRfxVRainTimeScale   = 0.25f;
static const float kRfxVRainBeadClock   = 0.80f;

float RainVs(float a, float b, float x) {
  float t = saturate((x - a) / (b - a));
  return t * t * (3.0f - 2.0f * t);
}

float3 RainNoise13(float p) {
  float3 p3 = frac(float3(p, p, p) * float3(0.1031f, 0.11369f, 0.13787f));
  p3 += dot(p3, p3.yzx + 19.19f);
  return frac(float3((p3.x + p3.y) * p3.z, (p3.x + p3.z) * p3.y, (p3.y + p3.z) * p3.x));
}

float RainNoise11(float t) {
  return frac(sin(t * 12345.564f) * 7658.76f);
}

float RainSaw(float b, float t) {
  return RainVs(0.0f, b, t) * RainVs(1.0f, b, t);
}

float RainHash12(float2 p) {
  float3 p3 = frac(float3(p.xyx) * 0.1031f);
  p3 += dot(p3, p3.yzx + 33.33f);
  return frac((p3.x + p3.y) * p3.z);
}

// Exact RealityFX running drops layer (rfx_vrain_layer in rfx_iv_vrain.glsl):
// uv.y increases UPWARD (+objPos.y), so uv.y += t*0.75*TRAIL_LENGTH moves drops strictly DOWNWARD (-Y).
float2 RainLayer(float2 uv, float t) {
  float2 uv0 = uv;
  uv.y += t * 0.75f * kRfxVRainTrailLen;
  float2 a = float2(6.0f, 1.0f);
  float2 grid = a * 2.0f;
  float2 id = floor(uv * grid);
  uv.y += RainNoise11(id.x);
  id = floor(uv * grid);
  float3 n = RainNoise13(id.x * 35.2f + id.y * 2376.1f);
  float ti = frac(t + (RainNoise11(id.x * 91.7f + id.y * 127.3f) - 0.5f) * kRfxVRainSpawnRand * 4.0f + n.z);
  float2 st = frac(uv * grid) - float2(0.5f, 0.0f);
  float wig = uv0.y * kRfxVRainWiggleFreq * kRfxVRainTrailLen;
  float x = (n.x - 0.5f) + sin(wig + sin(wig)) * kRfxVRainWiggle * (0.5f - abs(n.x - 0.5f)) * (n.z - 0.5f);
  x *= 0.7f * kRfxVRainTrailWidth;
  float y = (RainSaw(0.85f, ti) - 0.5f) * 0.9f + 0.5f;
  float d = length((st - float2(x, y)) * a.yx);
  float mainDrop = RainVs(0.42f, 0.04f, d);
  float r = sqrt(RainVs(1.0f, y, st.y));
  float cd = abs(st.x - x) / kRfxVRainTrailWidth;
  float below = RainVs(-kRfxVRainEdgeSoft, kRfxVRainEdgeSoft, st.y - y);
  // Smooth anti-aliased trail profile (avoids 1-pixel jagged/dotted edges on close cockpit glass).
  float trail = RainVs(0.28f * r, 0.04f * r, cd) * below * r * r * kRfxVRainTrailLen;
  float droplets = max(0.0f, sin(uv0.y * (1.0f - uv0.y) * kRfxVRainSpeckleFreq) - st.y)
                 * RainVs(0.24f * r, 0.02f * r, cd) * below * n.z * 0.55f;
  float dd = length(st - float2(x, frac(uv0.y * kRfxVRainOffsetFreq) + (st.y - 0.5f)));
  return float2(mainDrop + (droplets + RainVs(0.34f, 0.05f, dd) * 0.65f) * r * below, trail);
}

// Exact RealityFX static beads (rfx_vrain_static in rfx_iv_vrain.glsl) with smooth edge feathering.
float RainStatic(float2 uv, float t, float sparsity) {
  float2 id = floor(uv * 30.0f);
  if (RainHash12(id + 45.67f) > sparsity) return 0.0f;
  float clock = t * kRfxVRainBeadClock;
  float life = 0.2f + RainHash12(id + 1.0f) * 0.8f;
  float tv = clock + RainHash12(id) * 1000.0f;
  float phase = frac(tv / life);
  float k = floor(tv / life);
  float2 seed = id + float2(k, k * 1.5f);
  float2 pos = float2(RainHash12(seed + 2.0f), RainHash12(seed + 3.0f)) - 0.5f;
  float d = length((frac(uv * 30.0f) - 0.5f) - pos * kRfxVRainStaticJit);
  float radius = kRfxVRainStaticRad * (0.5f + RainHash12(seed + 5.0f) * 0.5f);
  return RainVs(radius, 0.02f, d) * RainVs(0.0f, 0.12f, phase) * RainVs(1.0f, 0.40f, phase);
}

float2 RainCombined(float2 uv, float t, float3 l, float sparsity, float runAmt) {
  float s = RainStatic(uv, t, sparsity) * l.x;
  float run = saturate(runAmt);
  if (run <= 0.001f) {
    return float2(RainVs(0.20f, 0.95f, s * (1.0f + kRfxVRainMerge * 0.5f)), 0.0f);
  }
  float2 d1 = RainLayer(uv, t) * (l.y * run);
  float2 d2 = RainLayer(uv * 1.85f, t) * (l.z * run);
  float big = max(d1.x, d2.x);
  float absorbed = RainStatic(uv + float2(0.0f, -0.015f), t, sparsity) * l.x * big * 0.85f;
  s = max(0.0f, s - absorbed * kRfxVRainAbsorb);
  float c = s * (1.0f + kRfxVRainMerge * 0.5f) + d1.x + d2.x + absorbed * (1.0f + kRfxVRainMerge);
  return float2(RainVs(0.20f, 0.95f, c), max(d1.y, d2.y));
}

float3 RainBumpNormal(float3 worldN, float3 worldPos, float mask, float bumpStrength, float viewDist) {
  float distFade = 1.0f - saturate((viewDist - 3.0f) / 27.0f);
  float k = 0.012f * max(bumpStrength, 0.0f) * distFade;
  if (k <= 1e-6f) return worldN;

  // Smooth the height field before finite differences so thin trails don't create aliased stair-steps.
  float h = mask * mask * (3.0f - 2.0f * mask);
  float3 sx = ddx(worldPos);
  float3 sy = ddy(worldPos);
  float mx = ddx(h);
  float my = ddy(h);
  float3 r1 = cross(sy, worldN);
  float3 r2 = cross(worldN, sx);
  float det = dot(sx, r1);
  float3 grad = ((det >= 0.0f) ? 1.0f : -1.0f) * (mx * r1 + my * r2);
  float gLen = length(grad);
  float safeDet = abs(det);
  // Soft-clamp extreme 1-pixel derivative spikes to keep bead & streak curvature smooth and anti-aliased.
  float maxSlope = safeDet * 28.0f;
  if (gLen > maxSlope && gLen > 1e-12f) {
    grad *= maxSlope / gLen;
  }
  float3 b = safeDet * worldN - k * grad;
  float len = length(b);
  if (isnan(len) || isinf(len) || len < 1e-12f || safeDet < 1e-12f) return worldN;
  return b / len;
}

float D_GTR(float NoH, float roughness, float gamma) {
  float a = max(roughness * roughness, 0.002f);
  float a2 = a * a;
  float denomBase = 1.0f + (a2 - 1.0f) * (NoH * NoH);
  if (abs(gamma - 2.0f) < 0.02f) {
    return a2 / (kPi * max(denomBase * denomBase, 1e-7f));
  }
  float g = clamp(gamma, 1.25f, 3.0f);
  float normNum = (g - 1.0f) * (a2 - 1.0f);
  float normDen = kPi * (1.0f - pow(a2, 1.0f - g));
  float c = normNum / (abs(normDen) > 1e-6f ? normDen : -1e-6f);
  return max(0.0f, c / pow(max(denomBase, 1e-5f), g));
}

float V_SmithGGX(float NoV, float NoL, float roughness) {
  float a = max(roughness * roughness, 0.002f);
  float a2 = a * a;
  float ggxV = NoL * sqrt(NoV * NoV * (1.0f - a2) + a2);
  float ggxL = NoV * sqrt(NoL * NoL * (1.0f - a2) + a2);
  return min(0.5f / max(ggxV + ggxL, 1e-5f), 0.25f);
}

float3 F_Schlick(float VoH, float3 F0) {
  float t = 1.0f - saturate(VoH);
  float t2 = t * t;
  return F0 + (1.0f - F0) * (t2 * t2 * t);
}

float3 GtrLobe(float3 N, float3 V, float3 L, float roughness, float3 F0, float gamma) {
  float NoL = saturate(dot(N, L));
  if (NoL <= 1e-4f) return float3(0.0f, 0.0f, 0.0f);
  float NoV = max(dot(N, V), 1e-4f);
  float3 H = normalize(L + V);
  float NoH = saturate(dot(N, H));
  float VoH = saturate(dot(V, H));
  float D = D_GTR(NoH, roughness, gamma);
  float Vis = V_SmithGGX(NoV, NoL, roughness);
  float3 F = F_Schlick(VoH, F0);
  float facing = smoothstep(0.0f, 0.08f, dot(N, V));
  return (D * Vis * NoL * facing) * F;
}

float3 PointLightSpec(float3 worldPos, float3 N, float3 V, float4 ptPos, float4 ptCol, float rainMask) {
  if (ptPos.w <= 1e-5f) return float3(0.0f, 0.0f, 0.0f);
  float3 toL = ptPos.xyz - worldPos;
  float dist = length(toL);
  float atten = saturate(1.0f - dist * ptPos.w);
  if (atten <= 1e-4f) return float3(0.0f, 0.0f, 0.0f);
  atten *= atten;
  float3 L = toL * rcp(max(dist, 1e-4f));
  return GtrLobe(N, V, L, 0.040f, float3(0.045f, 0.045f, 0.045f), 2.0f) * (rainMask * 1.50f) * ptCol.xyz * atten;
}

float4 main(GlassRainVaryings input) : SV_Target {
  const GlassRainDraw d = g_draw;
  const float rainAmount = saturate(d.rain0.x);
  const float densityMul = max(d.rain1.y, 0.0f);
  if (rainAmount <= 0.001f || densityMul <= 0.001f) {
    discard;
  }

  // Reconstruct geometric surface normal in both world space and car-body object space.
  float3 wx = ddx(input.world_pos);
  float3 wy = ddy(input.world_pos);
  float3 worldN = cross(wx, wy);
  float wLen = length(worldN);
  if (wLen < 1e-8f) discard;
  worldN /= wLen;

  float3 ox = ddx(input.obj_pos);
  float3 oy = ddy(input.obj_pos);
  float3 objN = cross(ox, oy);
  float oLen = length(objN);
  objN = (oLen > 1e-8f) ? (objN / oLen) : float3(0.0f, 1.0f, 0.0f);

  float3 viewVec = d.cam_pos.xyz - input.world_pos;
  float viewDist = length(viewVec);
  float3 V = viewVec * rcp(max(viewDist, 1e-5f));
  if (dot(worldN, V) < 0.0f) {
    worldN = -worldN;
    objN = -objN;
  }

  float3 w = pow(max(abs(objN), 1e-4f), 8.0f);
  w /= (w.x + w.y + w.z + 1e-6f);

  float rfxAmt = rainAmount * 0.40f * min(densityMul, 2.0f);
  float3 l = float3(RainVs(-0.5f, 1.0f, rfxAmt) * 2.0f,
                    RainVs(0.25f, 0.75f, rfxAmt),
                    RainVs(0.0f, 0.5f, rfxAmt));
  // Balanced window rain: prominent smooth downward streaks with natural circular beads.
  float sparsity = saturate(0.46f * densityMul * rainAmount);
  float effRunAmt = d.rain0.z * 0.85f;

  float3 p = input.obj_pos * (kRfxVRainTile / max(d.rain1.x, 0.10f));
  float t = d.rain0.y * kRfxVRainTimeScale;

  float flow = (p.z > 0.0f) ? -1.0f : 1.0f;
  float2 r = float2(0.0f, 0.0f);
  if (w.x > kRfxVRainPlaneCull) r += RainCombined(float2(p.z, p.y), t, l, sparsity, effRunAmt) * w.x;
  if (w.z > kRfxVRainPlaneCull) r += RainCombined(float2(p.x, p.y), t, l, sparsity, effRunAmt) * w.z;
  if (w.y > kRfxVRainPlaneCull) r += RainCombined(float2(p.x, p.z * flow), t, l, sparsity, effRunAmt) * w.y;

  float beadMask = saturate(r.x);
  float trail = saturate(r.y);
  float mask = saturate(beadMask + trail * 0.42f);
  if (mask <= 0.006f && trail <= 0.010f) {
    discard;
  }

  float bumpStrength = max(d.rain0.w, 0.0f);
  // Perturb normal from smooth bead+trail field, with trails contributing gentler curvature than round beads.
  float3 N = RainBumpNormal(worldN, input.world_pos, saturate(beadMask + trail * 0.24f), bumpStrength, viewDist);
  float distFade = smoothstep(42.0f, 8.0f, viewDist);
  float expFactor = max(d.cam_pos.w, 0.0625f);

  // Debug view 1: rain mask visualization
  if (d.rain1.w > 0.5f && d.rain1.w < 1.5f) {
    return float4(float3(mask, trail, 0.35f) * expFactor, saturate(mask + 0.30f));
  }

  // Smooth, anti-aliased glassy water-droplet refraction & MCLA-lit reflection:
  // - Edge feathering eliminates harsh pixel edges on both round beads and running streaks.
  // - edgeSlope is gated to round beads (beadMask) so thin trails stay soft and never double-line.
  // - Ambient & specular tint respond directly to MCLA's live celestial light and nearby point lights.
  float bumpFactor = saturate(bumpStrength);
  float3 nDelta = N - worldN;
  float edgeFeather = smoothstep(0.008f, 0.18f, max(mask, trail));
  float beadWeight = smoothstep(0.08f, 0.45f, beadMask);
  float edgeSlope = smoothstep(0.04f, 0.70f, length(nDelta) * (1.8f + 0.9f * bumpFactor)) * beadWeight;
  float domeUp = saturate(nDelta.y * 2.8f + beadMask * 0.24f) * (0.45f + 0.55f * bumpFactor);
  float domeDown = saturate(-nDelta.y * 2.4f) * (0.28f + 0.50f * bumpFactor) * beadWeight;
  float fres = 0.22f + 0.78f * pow(1.0f - saturate(dot(N, V)), 2.4f);

  // Pull live ambient color from MCLA's sun/moon + nearby street/garage point lights.
  float3 ptAmb = float3(0.0f, 0.0f, 0.0f);
  if (d.pt0_pos.w > 1e-5f) {
    float a0 = saturate(1.0f - length(d.pt0_pos.xyz - input.world_pos) * d.pt0_pos.w);
    ptAmb += d.pt0_col.xyz * (a0 * a0 * 0.015f);
  }
  if (d.pt1_pos.w > 1e-5f) {
    float a1 = saturate(1.0f - length(d.pt1_pos.xyz - input.world_pos) * d.pt1_pos.w);
    ptAmb += d.pt1_col.xyz * (a1 * a1 * 0.015f);
  }
  float lightLum = dot(max(d.light.xyz, 0.0f), float3(0.2126f, 0.7152f, 0.0722f));
  float ambScale = clamp(0.22f + lightLum * 0.020f, 0.22f, 0.55f);
  float3 skyTint = lerp(float3(0.72f, 0.80f, 0.92f),
                        saturate(normalize(max(d.light.xyz, float3(0.05f, 0.05f, 0.05f))) * 1.10f + 0.25f),
                        0.45f) * ambScale + min(ptAmb, float3(0.35f, 0.35f, 0.35f));

  float3 causticRgb = (domeUp * 0.68f + edgeSlope * 0.30f + fres * beadMask * 0.52f + trail * 0.24f) * skyTint;
  float3 meniscusRgb = float3(0.04f, 0.05f, 0.07f) * (domeDown * ambScale);

  // Direct sun/moon + dynamic point-light GTR/GGX highlights on each water bead.
  float3 specAdd = float3(0.0f, 0.0f, 0.0f);
  float ggxStrength = d.sun.w;
  if (ggxStrength > 1e-4f) {
    float3 L = normalize(d.sun.xyz + 1e-6f);
    float3 lightCol = d.light.xyz * 0.055f;
    float3 dropLobe = GtrLobe(N, V, L, 0.042f, float3(0.045f, 0.045f, 0.045f), 2.0f)
                    * (mask * (1.00f + 0.70f * bumpFactor));
    float3 ptSpec = (PointLightSpec(input.world_pos, N, V, d.pt0_pos, d.pt0_col, mask)
                  + PointLightSpec(input.world_pos, N, V, d.pt1_pos, d.pt1_col, mask)) * 0.055f;
    specAdd = (dropLobe * lightCol + ptSpec) * ggxStrength;
    specAdd = min(specAdd, float3(3.0f, 3.0f, 3.0f));
  }

  float rimAlpha = saturate((domeDown * 0.24f + edgeSlope * 0.18f + beadMask * 0.14f + trail * 0.11f) * distFade);
  float brightAlpha = saturate((domeUp * 0.40f + fres * beadMask * 0.34f + trail * 0.12f) * distFade);
  float alpha = saturate(max(rimAlpha, brightAlpha) * (0.60f + 0.40f * bumpFactor) * edgeFeather);
  float3 finalRgb = (lerp(meniscusRgb, causticRgb, saturate(brightAlpha / max(alpha, 1e-4f))) + specAdd * distFade) * expFactor;

  return float4(finalRgb, alpha);
}
