// LARecomp shader pack builder -- variant "car_paint" (see car_paint.h).

#include "shaderpack/variants/car_paint.h"

#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "shaderpack/pack_format.h"
#include "shaderpack/variants/car_selfrefl.h"
#include "shaderpack/variants/stage_constants.h"
#include "shaderpack/variants/text_edit.h"

namespace larecomp::shaderpack {

using namespace textedit;

namespace {

// ---- Pixel shader anchors --------------------------------------------------------------------------------
// Custom player/opponent paint (xCarPaintCustomizable::PS_CarPaint):
constexpr std::string_view kCustomShadowAnchor = "r1.x = saturate(r0.y + c250.z);";
constexpr std::string_view kCustomFlakeAnchor = "r12.z = ps;";
constexpr std::string_view kCustomAlbedoAnchor = "r7.xyz = r7.xyz * r0.yyy + r3.yzx;";

// Traffic paint (xAmbientCarPaint::PSAmbientCarPaint):
constexpr std::string_view kTrafficShadowAnchor = "r0.w = saturate(r0.z + c252.y);";
constexpr std::string_view kTrafficSpirvDl4 =
    "#define DL4 vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 1616, 0x10)\n";
constexpr std::string_view kTrafficDxilDl4 = "\tfloat4 DL4 : packoffset(c101);\n";
constexpr std::string_view kTrafficSpirvExpBias =
    "#define gInvColorExpBias vk::RawBufferLoad<float4>(g_PushConstants.PixelShaderConstants + 432, 0x10)\n";
constexpr std::string_view kTrafficDxilExpBias = "\tfloat4 gInvColorExpBias : packoffset(c27);\n";

// Player/opponent glass (xCarGlass::PS_GlassFront):
constexpr std::string_view kCarGlassShadowAnchor = "r8.x = saturate(r8.x + c250.z);";

// Traffic glass (xAmbientCarGlass::PSAmbientGlassFront):
constexpr std::string_view kTrafficGlassShadowAnchor = "ps = saturate(c252.y + r0.z);";

// Shared end-of-shader anchors (present in all 5 shaders, untouched by car_selfrefl and gbuffer):
constexpr std::string_view kAlphaTestAnchor = "[branch] if (g_SpecConstants() & SPEC_CONSTANT_ALPHA_TEST)";
constexpr std::string_view kGBufferNormalAnchor = "oC1 = GbRt1Encode(gbN);";
constexpr std::string_view kGBufferFaceNormalAnchor = "oC1 = GbRt1Encode(GbFaceNormal(gbDx, gbDy, -gbP));";
constexpr std::string_view kGBufferNormalReplacement = "oC1 = GbRt1Encode(carPaintN);";

// ---- HLSL helper library (GTR/GGX specular + CPU-gWorldInv triplanar raindrops for paint & glass) --------
constexpr std::string_view kCarPaintHelper = R"HLSL(// LARecomp variant car_paint (src/shaderpack/variants/car_paint.cpp):
// Paint-aware GTR/GGX sun & moon specular + procedural object-space triplanar raindrops on paint & glass.
// Constants (112 bytes, 7 x float4):
//   g_CarPaintSun   : xyz = light dir (toward sun/moon, normalized), w = ggx_strength
//   g_CarPaintLight : xyz = light radiance color (linear), w = gtr_gamma (2.0 = GGX)
//   g_CarPaintRain0 : x = rain_amount (0..1), y = rain_time_s, z = rain_running, w = rain_bump
//   g_CarPaintRain1 : x = rain_size, y = flake_spec, z = wet_gloss, w = debug_view (0..3)
//   g_CarPaintInvM0..2 : 3x4 row-major inverse of the car's live gWorld matrix (CPU-computed per draw)
//   g_CarPaintPt0Pos   : xyz = dynamic point light 0 world pos (garage/traffic/lamp), w = invRange (0 = off)
//   g_CarPaintPt0Col   : xyz = dynamic point light 0 linear RGB radiance, w = rain_body_density (0.0..2.5)
//   g_CarPaintPt1Pos   : xyz = dynamic point light 1 world pos, w = invRange (0 = off)
//   g_CarPaintPt1Col   : xyz = dynamic point light 1 linear RGB radiance, w = rain_window_density (0.0..2.5)

static const float kCarPaintPi = 3.14159265f;

// Exact RealityFX gtaiv-ce / gtav-legacy vehicle rain constants (rfx_iv_vrain.glsl):
static const float kRfxVRainTile        = 3.0f;   // grid repeats per metre of bodywork
static const float kRfxVRainPlaneCull   = 0.01f;  // triplanar projections below this weight are skipped
static const float kRfxVRainStaticJit   = 0.40f;  // jitter + radius <= 0.5 keeps beads inside cell
static const float kRfxVRainStaticRad   = 0.30f;
static const float kRfxVRainAbsorb      = 0.75f;  // how much of a bead a passing drop takes away
static const float kRfxVRainMerge       = 0.40f;  // how much a drop grows when absorbing a bead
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

// Smoothstep that also runs downhill (a > b), matching rfx_vs() in rfx_iv_vrain.glsl.
float CarRainVs(float a, float b, float x)
{
    float t = saturate((x - a) / (b - a));
    return t * t * (3.0f - 2.0f * t);
}

float3 CarRainNoise13(float p)
{
    float3 p3 = frac(float3(p, p, p) * float3(0.1031f, 0.11369f, 0.13787f));
    p3 += dot(p3, p3.yzx + 19.19f);
    return frac(float3((p3.x + p3.y) * p3.z, (p3.x + p3.z) * p3.y, (p3.y + p3.z) * p3.x));
}

float CarRainNoise11(float t)
{
    return frac(sin(t * 12345.564f) * 7658.76f);
}

float CarRainSaw(float b, float t)
{
    return CarRainVs(0.0f, b, t) * CarRainVs(1.0f, b, t);
}

float CarPaintHash12(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031f);
    p3 += dot(p3, p3.yzx + 33.33f);
    return frac((p3.x + p3.y) * p3.z);
}

// Exact RealityFX running drops layer (rfx_vrain_layer in rfx_iv_vrain.glsl):
// uv.y increases UPWARD (+objPos.y), so uv.y += t*0.75*TRAIL_LENGTH moves drops strictly DOWNWARD (-Y).
// Returns float2(dropAndTrailDroplets, wetTrail).
float2 CarRainLayer(float2 uv, float t)
{
    float2 uv0 = uv;
    uv.y += t * 0.75f * kRfxVRainTrailLen;
    float2 a = float2(6.0f, 1.0f);
    float2 grid = a * 2.0f;
    float2 id = floor(uv * grid);
    uv.y += CarRainNoise11(id.x);
    id = floor(uv * grid);
    float3 n = CarRainNoise13(id.x * 35.2f + id.y * 2376.1f);
    float ti = frac(t + (CarRainNoise11(id.x * 91.7f + id.y * 127.3f) - 0.5f) * kRfxVRainSpawnRand * 4.0f + n.z);
    float2 st = frac(uv * grid) - float2(0.5f, 0.0f);
    float wig = uv0.y * kRfxVRainWiggleFreq * kRfxVRainTrailLen;
    float x = (n.x - 0.5f) + sin(wig + sin(wig)) * kRfxVRainWiggle * (0.5f - abs(n.x - 0.5f)) * (n.z - 0.5f);
    x *= 0.7f * kRfxVRainTrailWidth;
    float y = (CarRainSaw(0.85f, ti) - 0.5f) * 0.9f + 0.5f;
    float d = length((st - float2(x, y)) * a.yx);
    float mainDrop = CarRainVs(0.4f, 0.0f, d);
    float r = sqrt(CarRainVs(1.0f, y, st.y));
    float cd = abs(st.x - x) / kRfxVRainTrailWidth;
    float below = CarRainVs(-kRfxVRainEdgeSoft, kRfxVRainEdgeSoft, st.y - y);
    float trail = CarRainVs(0.23f * r, 0.15f * r * r, cd) * below * r * r * kRfxVRainTrailLen;
    float droplets = max(0.0f, sin(uv0.y * (1.0f - uv0.y) * kRfxVRainSpeckleFreq) - st.y)
                   * CarRainVs(0.2f * r, 0.0f, cd) * below * n.z;
    float dd = length(st - float2(x, frac(uv0.y * kRfxVRainOffsetFreq) + (st.y - 0.5f)));
    return float2(mainDrop + (droplets + CarRainVs(0.3f, 0.0f, dd)) * r * below, trail);
}

// Exact RealityFX static beads (rfx_vrain_static in rfx_iv_vrain.glsl):
// Each bead lives 1-5s at a random spot in its cell, popping in and evaporating with per-axis cycle seed.
float CarRainStatic(float2 uv, float t, float sparsity)
{
    float2 id = floor(uv * 30.0f);
    if (CarPaintHash12(id + 45.67f) > sparsity) return 0.0f;
    float clock = t * kRfxVRainBeadClock;
    float life = 0.2f + CarPaintHash12(id + 1.0f) * 0.8f;
    float tv = clock + CarPaintHash12(id) * 1000.0f;
    float phase = frac(tv / life);
    float k = floor(tv / life);
    float2 seed = id + float2(k, k * 1.5f);
    float2 pos = float2(CarPaintHash12(seed + 2.0f), CarPaintHash12(seed + 3.0f)) - 0.5f;
    float d = length((frac(uv * 30.0f) - 0.5f) - pos * kRfxVRainStaticJit);
    float radius = kRfxVRainStaticRad * (0.5f + CarPaintHash12(seed + 5.0f) * 0.5f);
    return CarRainVs(radius, 0.0f, d) * CarRainVs(0.0f, 0.1f, phase) * CarRainVs(1.0f, 0.4f, phase);
}

// Exact RealityFX combined projection: static beads + 2 running drop octaves + wake bead absorption.
float2 CarRainCombined(float2 uv, float t, float3 l, float sparsity, float runAmt)
{
    float s = CarRainStatic(uv, t, sparsity) * l.x;
    float run = saturate(runAmt);
    if (run <= 0.001f) return float2(CarRainVs(0.3f, 1.0f, s * (1.0f + kRfxVRainMerge * 0.5f)), 0.0f);
    float2 d1 = CarRainLayer(uv, t) * (l.y * run);
    float2 d2 = CarRainLayer(uv * 1.85f, t) * (l.z * run);
    float big = max(d1.x, d2.x);
    float absorbed = CarRainStatic(uv + float2(0.0f, -0.015f), t, sparsity) * l.x * big * 0.85f;
    s = max(0.0f, s - absorbed * kRfxVRainAbsorb);
    float c = s * (1.0f + kRfxVRainMerge * 0.5f) + d1.x + d2.x + absorbed * (1.0f + kRfxVRainMerge);
    return float2(CarRainVs(0.3f, 1.0f, c), max(d1.y, d2.y));
}

// Combined triplanar raindrop field in MCLA car-body object space (Y-up, Z-forward).
// Matches rfx_vrain_mask() scale (3.0 repeats/m / size), sparsity (0.22 body / 0.42 glass), and drop/trail weights.
// Returns float2(combinedMask, wetTrail).
float2 CarRainTriplanar(float3 objPos, float3 objN, float3 worldN, float amount, float timeS, float runningAmt, float sizeScale, bool isGlass)
{
    // Lower doors, curved fenders, and side skirts curve inward (worldN.y down to -0.45);
    // only mask out the flat chassis underbody/belly (worldN.y < -0.78).
    float upward = isGlass ? 1.0f : smoothstep(-0.78f, -0.30f, worldN.y);
    if (upward <= 0.001f || amount <= 0.001f) return float2(0.0f, 0.0f);

    float densityMul = isGlass ? max(g_CarPaintPt1Col.w, 0.0f) : max(g_CarPaintPt0Col.w, 0.0f);
    if (densityMul <= 0.001f) return float2(0.0f, 0.0f);

    float3 w = pow(max(abs(objN), 1e-4f), 8.0f);
    w /= (w.x + w.y + w.z + 1e-6f);

    // RealityFX amount scale: 0..1 rain maps to 0..0.40 on gtav-legacy's internal scale.
    float rfxAmt = amount * 0.40f * min(densityMul, 2.0f);
    float3 l = float3(CarRainVs(-0.5f, 1.0f, rfxAmt) * 2.0f,
                      CarRainVs(0.25f, 0.75f, rfxAmt),
                      CarRainVs(0.0f, 0.5f, rfxAmt));
    // Windows favour dense circular static droplets with lighter, sparser running streaks;
    // car body paint balances beads with fuller running streaks and wet trails.
    float baseSparsity = isGlass ? 0.58f : 0.22f;
    float sparsity = saturate(baseSparsity * densityMul * amount);
    float effRunAmt = isGlass ? (runningAmt * 0.45f) : runningAmt;

    float3 p = objPos * (kRfxVRainTile / max(sizeScale, 0.10f));
    float t = timeS * kRfxVRainTimeScale;

    // MCLA object space: Y-up, Z-forward.
    // Sides (w.x): (p.z, p.y) -> drops run strictly DOWN -Y.
    // Front/rear bumpers & windshields (w.z): (p.x, p.y) -> drops run strictly DOWN -Y.
    // Roof/hood/trunk (w.y): (p.x, p.z * flow) -> drops run outward along +/-Z.
    float flow = (p.z > 0.0f) ? -1.0f : 1.0f;
    float2 r = float2(0.0f, 0.0f);
    if (w.x > kRfxVRainPlaneCull) r += CarRainCombined(float2(p.z, p.y), t, l, sparsity, effRunAmt) * w.x;
    if (w.z > kRfxVRainPlaneCull) r += CarRainCombined(float2(p.x, p.y), t, l, sparsity, effRunAmt) * w.z;
    if (w.y > kRfxVRainPlaneCull) r += CarRainCombined(float2(p.x, p.z * flow), t, l, sparsity, effRunAmt) * w.y;

    float dropW = 1.0f;
    float trailW = isGlass ? 0.22f : 1.0f;
    float mask = saturate((r.x * dropW + r.y * trailW) * upward);
    return float2(mask, saturate(r.y * upward));
}

// Mikkelsen (2020) tangent-less surface-gradient normal perturbation (exact rfx_vrain_bump in rfx_iv_vrain.glsl).
float3 CarRainBumpNormal(float3 worldN, float3 worldPos, float mask, float bumpStrength, float viewDist)
{
    float distFade = 1.0f - saturate((viewDist - 3.0f) / (30.0f - 3.0f));
    float k = 0.010f * max(bumpStrength, 0.0f) * distFade;
    if (k <= 1e-6f) return worldN;

    float3 sx = ddx(worldPos);
    float3 sy = ddy(worldPos);
    float mx = ddx(mask);
    float my = ddy(mask);
    float3 r1 = cross(sy, worldN);
    float3 r2 = cross(worldN, sx);
    float det = dot(sx, r1);
    float3 grad = ((det >= 0.0f) ? 1.0f : -1.0f) * (mx * r1 + my * r2);
    float3 b = abs(det) * worldN - k * grad;
    float len = length(b);
    if (isnan(len) || isinf(len) || len < 1e-12f || abs(det) < 1e-12f) return worldN;
    return b / len;
}

// Generalized Trowbridge-Reitz (GTR) normal distribution function.
// gamma = 2.0 reduces to exact GGX; gamma < 2.0 widens clearcoat halo; gamma > 2.0 tightens tail.
float CarPaintD_GTR(float NoH, float roughness, float gamma)
{
    float a = max(roughness * roughness, 0.002f);
    float a2 = a * a;
    float denomBase = 1.0f + (a2 - 1.0f) * (NoH * NoH);
    if (abs(gamma - 2.0f) < 0.02f)
    {
        return a2 / (kCarPaintPi * max(denomBase * denomBase, 1e-7f));
    }
    float g = clamp(gamma, 1.25f, 3.0f);
    float normNum = (g - 1.0f) * (a2 - 1.0f);
    float normDen = kCarPaintPi * (1.0f - pow(a2, 1.0f - g));
    float c = normNum / (abs(normDen) > 1e-6f ? normDen : -1e-6f);
    return max(0.0f, c / pow(max(denomBase, 1e-5f), g));
}

// Smith-GGX height-correlated visibility with RealityFX rfx_ggx.hlsl grazing clamp (min(vis, 0.25)).
float CarPaintV_SmithGGX(float NoV, float NoL, float roughness)
{
    float a = max(roughness * roughness, 0.002f);
    float a2 = a * a;
    float ggxV = NoL * sqrt(NoV * NoV * (1.0f - a2) + a2);
    float ggxL = NoV * sqrt(NoL * NoL * (1.0f - a2) + a2);
    float vis = 0.5f / max(ggxV + ggxL, 1e-5f);
    return min(vis, 0.25f);
}

float3 CarPaintF_Schlick(float VoH, float3 F0)
{
    float t = 1.0f - saturate(VoH);
    float t2 = t * t;
    return F0 + (1.0f - F0) * (t2 * t2 * t);
}

// Single GTR/GGX specular lobe (ported from RealityFX gtav-legacy rfx_ggx.hlsl).
float3 CarPaintGtrLobe(float3 N, float3 V, float3 L, float roughness, float3 F0, float gamma)
{
    float NoL = saturate(dot(N, L));
    if (NoL <= 1e-4f) return float3(0.0f, 0.0f, 0.0f);
    float NoV = max(dot(N, V), 1e-4f);
    float3 H = normalize(L + V);
    float NoH = saturate(dot(N, H));
    float VoH = saturate(dot(V, H));
    float D = CarPaintD_GTR(NoH, roughness, gamma);
    float Vis = CarPaintV_SmithGGX(NoV, NoL, roughness);
    float3 F = CarPaintF_Schlick(VoH, F0);
    float facing = smoothstep(0.0f, 0.08f, dot(N, V));
    return (D * Vis * NoL * facing) * F;
}

// Per-pixel GTR/GGX specular from one of MCLA's dynamic point lights (garage lights, traffic lights, street lamps).
float3 CarPaintPointLightSpec(
    float3 worldPos, float3 N, float3 V, float3 Nf,
    float4 ptPos, float4 ptCol,
    float primaryRough, float primaryGain, float3 coatF0, float gtrGamma,
    float rainHeight, float flakeBoost, float flakeRough, float3 metalTint)
{
    if (ptPos.w <= 1e-5f) return float3(0.0f, 0.0f, 0.0f);
    float3 toL = ptPos.xyz - worldPos;
    float dist = length(toL);
    float atten = saturate(1.0f - dist * ptPos.w);
    if (atten <= 1e-4f) return float3(0.0f, 0.0f, 0.0f);
    atten *= atten;
    float3 L = toL * rcp(max(dist, 1e-4f));
    float3 lobe = CarPaintGtrLobe(N, V, L, primaryRough, coatF0, gtrGamma) * primaryGain;
    if (rainHeight > 0.02f)
    {
        lobe += CarPaintGtrLobe(N, V, L, 0.050f, float3(0.04f, 0.04f, 0.04f), 2.0f) * (rainHeight * 1.15f);
    }
    if (flakeBoost > 0.01f)
    {
        lobe += CarPaintGtrLobe(Nf, V, L, flakeRough, metalTint * 0.42f, 2.0f) * (flakeBoost * 0.90f);
    }
    return lobe * ptCol.xyz * atten;
}

// Compute car-body object-space position & normal from world space using CPU-inverted gWorld.
void CarPaintWorldToObj(float3 worldPos, float3 worldN, out float3 objPos, out float3 objN, out bool valid)
{
    float m0LenSq = dot(g_CarPaintInvM0.xyz, g_CarPaintInvM0.xyz);
    valid = (m0LenSq > 1e-4f);
    if (valid)
    {
        float4 wp = float4(worldPos, 1.0f);
        objPos = float3(dot(g_CarPaintInvM0, wp), dot(g_CarPaintInvM1, wp), dot(g_CarPaintInvM2, wp));
        objN = normalize(float3(dot(g_CarPaintInvM0.xyz, worldN), dot(g_CarPaintInvM1.xyz, worldN), dot(g_CarPaintInvM2.xyz, worldN)) + 1e-6f);
    }
    else
    {
        objPos = worldPos;
        objN = worldN;
    }
}

struct CarPaintEvalOut
{
    float3 color;
    float3 normal;
};

// Full paint-aware GTR/GGX + raindrop evaluation for custom and traffic car paint.
CarPaintEvalOut CarPaintEvaluate(
    float3 baseColorOut,
    float3 worldPos,
    float3 worldNIn,
    float3 viewVecIn,
    float3 paintAlbedo,
    float3 flakeRaw,
    float flakeAmp,
    float specIntensity,
    float specPower,
    float fresnelF0,
    float vinylAlpha,
    float shadowVis,
    float bakedAo,
    float invColorExpBias)
{
    CarPaintEvalOut res;
    float3 worldN = normalize(worldNIn + 1e-6f);
    float viewDist = length(viewVecIn);
    float3 V = viewVecIn * rcp(max(viewDist, 1e-5f));

    // 1. Procedural object-space triplanar raindrops using CPU-inverted gWorld.
    float rainAmount = saturate(g_CarPaintRain0.x);
    float2 rainMask = float2(0.0f, 0.0f);
    float3 N = worldN;
    [branch] if (rainAmount > 0.001f)
    {
        float3 objPos, objN;
        bool hasObj;
        CarPaintWorldToObj(worldPos, worldN, objPos, objN, hasObj);
        if (hasObj)
        {
            rainMask = CarRainTriplanar(objPos, objN, worldN, rainAmount, g_CarPaintRain0.y, g_CarPaintRain0.z, g_CarPaintRain1.x, false);
            N = CarRainBumpNormal(worldN, worldPos, rainMask.x, g_CarPaintRain0.w, viewDist);
        }
    }
    res.normal = N;

    // 2. Classify MCLA paint finish from live DL0/DL1/DL4 + vinyl alpha (calibrated from live MCLA telemetry:
    // DL0.y ~ 0.1..2.0, DL0.w ~ 0.5..4.0, DL1.y ~ 0.03..0.15, DL4.y ~ 0.0..0.5).
    float specGloss = saturate(specIntensity * 0.65f);
    float clearcoatMask = smoothstep(0.15f, 0.55f, specGloss);
    float flakeMask = saturate(abs(flakeAmp) * 3.2f) * (1.0f - saturate(vinylAlpha));
    float wetness = saturate(rainAmount * 0.45f + rainMask.y * 0.55f + rainMask.x * 0.35f) * g_CarPaintRain1.z;

    float powerNorm = saturate((specPower - 0.5f) / 3.0f);
    float coatRough = lerp(0.13f, 0.055f, powerNorm);
    coatRough = lerp(coatRough, 0.040f, wetness * 0.65f);
    float matteRough = lerp(0.52f, 0.32f, powerNorm);
    matteRough = lerp(matteRough, 0.18f, wetness * 0.70f);
    float flakeRough = lerp(0.28f, 0.15f, powerNorm);

    // Subtle wet darkening + overcast droplet dome shading (so beads read clearly even in overcast storms).
    float3 outColor = baseColorOut;
    if (wetness > 0.001f)
    {
        float darkAmt = lerp(0.14f, 0.06f, clearcoatMask);
        outColor *= lerp(1.0f, 1.0f - darkAmt, wetness);
    }
    if (rainMask.x > 0.01f)
    {
        float distFade = smoothstep(38.0f, 8.0f, viewDist);
        // Sky-facing droplet dome catches ambient sky light while bottom rim refracts slightly darker.
        float domeSky = saturate((N.y - worldN.y) * 2.4f);
        float domeShadow = saturate((worldN.y - N.y) * 1.8f);
        float fres = pow(1.0f - saturate(dot(N, V)), 3.0f);
        outColor *= (1.0f - domeShadow * 0.18f * distFade);
        outColor += (domeSky * 0.14f + fres * rainMask.x * 0.10f) * distFade * invColorExpBias;
    }

    // 3. Paint-aware GTR/GGX sun & moon specular.
    float3 specAdd = float3(0.0f, 0.0f, 0.0f);
    float ggxStrength = g_CarPaintSun.w;
    [branch] if (ggxStrength > 1e-4f)
    {
        float3 L = normalize(g_CarPaintSun.xyz + 1e-6f);
        float3 lightCol = g_CarPaintLight.xyz * invColorExpBias;
        float gtrGamma = g_CarPaintLight.w;
        float shadowFactor = saturate(shadowVis) * lerp(0.35f, 1.0f, saturate(bakedAo));

        float f0Scalar = clamp(fresnelF0, 0.04f, 0.10f);
        float3 coatF0 = float3(f0Scalar, f0Scalar, f0Scalar);
        float effectiveCoat = max(clearcoatMask, wetness * 0.75f);
        float primaryRough = lerp(matteRough, coatRough, effectiveCoat);
        float primaryGain = lerp(0.40f, 1.0f, effectiveCoat);
        float3 primaryLobe = CarPaintGtrLobe(N, V, L, primaryRough, coatF0, gtrGamma) * primaryGain;

        float3 dropLobe = float3(0.0f, 0.0f, 0.0f);
        if (rainMask.x > 0.02f)
        {
            dropLobe = CarPaintGtrLobe(N, V, L, 0.050f, float3(0.04f, 0.04f, 0.04f), 2.0f) * (rainMask.x * 1.15f);
        }

        float3 flakeLobe = float3(0.0f, 0.0f, 0.0f);
        float flakeBoost = flakeMask * g_CarPaintRain1.y;
        float3 Nf = N;
        float3 metalTint = float3(0.85f, 0.85f, 0.85f);
        if (flakeBoost > 0.01f)
        {
            Nf = normalize(N + flakeRaw * (abs(flakeAmp) * 0.55f));
            metalTint = lerp(float3(0.85f, 0.85f, 0.85f), saturate(paintAlbedo * 1.35f + 0.15f), 0.75f);
            flakeLobe = CarPaintGtrLobe(Nf, V, L, flakeRough, metalTint * 0.42f, 2.0f) * (flakeBoost * 1.05f);
        }

        specAdd = (primaryLobe + dropLobe + flakeLobe) * lightCol * (ggxStrength * shadowFactor);

        // Dynamic point lights from MCLA's car VS constants (garage lights, traffic lights, street/tunnel lamps).
        float3 ptSpec = CarPaintPointLightSpec(
            worldPos, N, V, Nf, g_CarPaintPt0Pos, g_CarPaintPt0Col,
            primaryRough, primaryGain, coatF0, gtrGamma, rainMask.x, flakeBoost, flakeRough, metalTint);
        ptSpec += CarPaintPointLightSpec(
            worldPos, N, V, Nf, g_CarPaintPt1Pos, g_CarPaintPt1Col,
            primaryRough, primaryGain, coatF0, gtrGamma, rainMask.x, flakeBoost, flakeRough, metalTint);
        specAdd += ptSpec * (invColorExpBias * ggxStrength * lerp(0.35f, 1.0f, saturate(bakedAo)));

        specAdd = min(specAdd, float3(16.0f, 16.0f, 16.0f) * max(invColorExpBias, 0.0625f));
        outColor += specAdd;
    }

    // 4. Optional F4 debug visualizations.
    float debugMode = g_CarPaintRain1.w;
    [branch] if (debugMode > 0.5f)
    {
        float scale = max(invColorExpBias, 0.0625f);
        if (debugMode < 1.5f)
        {
            outColor = float3(rainMask.x, rainMask.y, smoothstep(-0.35f, 0.12f, worldN.y) * 0.25f) * scale;
        }
        else if (debugMode < 2.5f)
        {
            outColor = float3(1.0f - clearcoatMask, flakeMask, clearcoatMask) * scale;
        }
        else
        {
            outColor = specAdd;
        }
    }

    res.color = outColor;
    return res;
}

// Glass evaluation for exterior & first-person interior windshields & windows.
float4 CarGlassEvaluate(
    float4 baseOut,
    float3 worldPos,
    float3 worldNIn,
    float3 viewVecIn,
    float shadowVis,
    float invColorExpBias,
    bool flipForInterior,
    out float3 outNormal)
{
    float3 worldN = normalize(worldNIn + 1e-6f);
    float viewDist = length(viewVecIn);
    float3 V = viewVecIn * rcp(max(viewDist, 1e-5f));
    if (flipForInterior && dot(worldN, V) < 0.0f) worldN = -worldN;

    float rainAmount = saturate(g_CarPaintRain0.x);
    float2 rainMask = float2(0.0f, 0.0f);
    float3 N = worldN;
    [branch] if (rainAmount > 0.001f)
    {
        float3 objPos, objN;
        bool hasObj;
        CarPaintWorldToObj(worldPos, worldN, objPos, objN, hasObj);
        if (hasObj)
        {
            rainMask = CarRainTriplanar(objPos, objN, worldN, rainAmount, g_CarPaintRain0.y, g_CarPaintRain0.z, g_CarPaintRain1.x, true);
            N = CarRainBumpNormal(worldN, worldPos, rainMask.x, g_CarPaintRain0.w * 1.25f, viewDist);
        }
    }
    outNormal = N;

    float4 res = baseOut;
    float distFade = smoothstep(45.0f, 10.0f, viewDist);
    float bumpFactor = saturate(g_CarPaintRain0.w * 0.85f);
    if (rainMask.x > 0.01f || rainMask.y > 0.02f)
    {
        float3 nDelta = N - worldN;
        float edgeSlope = saturate(length(nDelta) * (2.4f + 1.2f * bumpFactor));
        float domeSky = saturate(nDelta.y * 3.6f + rainMask.x * 0.38f) * (0.50f + 0.60f * bumpFactor);
        float domeShadow = saturate(-nDelta.y * 3.0f) * (0.35f + 0.60f * bumpFactor);
        float fres = 0.30f + 0.70f * pow(1.0f - saturate(dot(N, V)), 2.2f);
        float glint = (domeSky * 0.62f + edgeSlope * 0.34f + fres * rainMask.x * 0.55f + rainMask.y * 0.12f) * distFade;
        res.xyz = res.xyz * (1.0f - domeShadow * 0.22f * distFade) + glint * float3(0.88f, 0.93f, 1.00f) * invColorExpBias;
        if (!flipForInterior)
        {
            res.w = saturate(res.w + (rainMask.x * 0.22f + edgeSlope * 0.14f + rainMask.y * 0.06f) * distFade);
        }
        else
        {
            res.w = saturate(res.w + saturate(glint * 0.50f + domeShadow * 0.25f) * 0.22f);
        }
    }

    float ggxStrength = g_CarPaintSun.w;
    [branch] if (ggxStrength > 1e-4f)
    {
        float3 L = normalize(g_CarPaintSun.xyz + 1e-6f);
        float3 lightCol = g_CarPaintLight.xyz * invColorExpBias;
        float gtrGamma = g_CarPaintLight.w;
        float3 glassLobe = CarPaintGtrLobe(N, V, L, 0.055f, float3(0.045f, 0.045f, 0.045f), gtrGamma);
        float3 dropLobe = (rainMask.x > 0.02f)
            ? CarPaintGtrLobe(N, V, L, 0.042f, float3(0.04f, 0.04f, 0.04f), 2.0f) * (rainMask.x * 1.35f)
            : float3(0.0f, 0.0f, 0.0f);
        float3 specAdd = (glassLobe + dropLobe) * lightCol * (ggxStrength * saturate(shadowVis));
        float3 ptSpec = CarPaintPointLightSpec(
            worldPos, N, V, N, g_CarPaintPt0Pos, g_CarPaintPt0Col,
            0.055f, 1.0f, float3(0.045f, 0.045f, 0.045f), gtrGamma, rainMask.x, 0.0f, 0.2f, float3(1.0f, 1.0f, 1.0f));
        ptSpec += CarPaintPointLightSpec(
            worldPos, N, V, N, g_CarPaintPt1Pos, g_CarPaintPt1Col,
            0.055f, 1.0f, float3(0.045f, 0.045f, 0.045f), gtrGamma, rainMask.x, 0.0f, 0.2f, float3(1.0f, 1.0f, 1.0f));
        specAdd += ptSpec * (invColorExpBias * ggxStrength);
        specAdd = min(specAdd, float3(16.0f, 16.0f, 16.0f) * max(invColorExpBias, 0.0625f));
        res.xyz += specAdd;
    }

    float debugMode = g_CarPaintRain1.w;
    [branch] if (debugMode > 0.5f && debugMode < 1.5f)
    {
        res.xyz = float3(rainMask.x, rainMask.y, 0.35f) * max(invColorExpBias, 0.0625f);
        res.w = max(res.w, saturate(rainMask.x + 0.25f));
    }
    return res;
}
)HLSL";

// Per-shader tail calls inserted right before ALPHA_TEST / applyBlendPremult.
constexpr std::string_view kCustomPaintTail =
    "\t// car_paint (car_paint.cpp): paint-aware GTR/GGX sun/moon specular + procedural raindrops\n"
    "\tCarPaintEvalOut carPaintRes = CarPaintEvaluate(\n"
    "\t\toC0.xyz, iTexCoord1.xyz, iTexCoord2.xyz, iTexCoord6.xyz,\n"
    "\t\tcarPaintAlbedo, carPaintFlake,\n"
    "\t\tDL4.y, DL0.y, DL0.w, DL1.y, r9.w, carPaintShadow, iTexCoord4.w, gInvColorExpBias.x);\n"
    "\toC0.xyz = carPaintRes.color;\n"
    "\tfloat3 carPaintN = carPaintRes.normal;\n";

constexpr std::string_view kTrafficPaintTail =
    "\t// car_paint (car_paint.cpp): paint-aware GTR/GGX sun/moon specular + procedural raindrops\n"
    "\tCarPaintEvalOut carPaintRes = CarPaintEvaluate(\n"
    "\t\toC0.xyz, iTexCoord0.xyz, iTexCoord1.xyz, iTexCoord4.xyz,\n"
    "\t\tr6.xzy, float3(0.0f, 0.0f, 0.0f),\n"
    "\t\t0.0f, DL0.y, DL0.w, 0.045f, 0.0f, carPaintShadow, 1.0f, gInvColorExpBias.x);\n"
    "\toC0.xyz = carPaintRes.color;\n"
    "\tfloat3 carPaintN = carPaintRes.normal;\n";

constexpr std::string_view kCarGlassTail =
    "\t// car_paint (car_paint.cpp): windshield/window GTR/GGX specular + procedural raindrops\n"
    "\tfloat3 carPaintN = iTexCoord2.xyz;\n"
    "\toC0 = CarGlassEvaluate(oC0, iTexCoord1.xyz, iTexCoord2.xyz, iTexCoord3.xyz, carPaintShadow, gInvColorExpBias.x, false, carPaintN);\n";

constexpr std::string_view kInteriorGlassTail =
    "\t// car_paint (car_paint.cpp): first-person cockpit windshield/window raindrops + GTR/GGX specular\n"
    "\tfloat3 carPaintN = iTexCoord2.xyz;\n"
    "\toC0 = CarGlassEvaluate(oC0, iTexCoord1.xyz, iTexCoord2.xyz, gViewInverse(3).xyz - iTexCoord1.xyz, 1.0f, gInvColorExpBias.x, true, carPaintN);\n";

constexpr std::string_view kTrafficGlassTail =
    "\t// car_paint (car_paint.cpp): traffic windshield/window GTR/GGX specular + procedural raindrops\n"
    "\tfloat3 carPaintN = iTexCoord1.xyz;\n"
    "\toC0 = CarGlassEvaluate(oC0, iTexCoord0.xyz, iTexCoord1.xyz, gViewInverse(3).xyz - iTexCoord0.xyz, carPaintShadow, gInvColorExpBias.x, false, carPaintN);\n";

constexpr std::string_view kOpaqueGlassTail =
    "\t// car_paint (car_paint.cpp): opaque tinted window GTR/GGX specular + procedural raindrops\n"
    "\tfloat3 carPaintN = iTexCoord2.xyz;\n"
    "\toC0 = CarGlassEvaluate(oC0, iTexCoord1.xyz, iTexCoord2.xyz, iTexCoord3.xyz, 1.0f, gInvColorExpBias.x, false, carPaintN);\n";

constexpr std::string_view kHoodCarbonTail =
    "\t// car_paint (car_paint.cpp): carbon-fiber hood GTR/GGX clearcoat + procedural raindrops\n"
    "\tCarPaintEvalOut carPaintRes = CarPaintEvaluate(\n"
    "\t\toC0.xyz, iTexCoord1.xyz, iTexCoord2.xyz, gViewInverse(3).xyz - iTexCoord1.xyz,\n"
    "\t\tBaseColorC.xyz, float3(0.0f, 0.0f, 0.0f),\n"
    "\t\t0.0f, 0.35f, 0.25f, 0.08f, 0.0f, 1.0f, iColor0.w, gInvColorExpBias.x);\n"
    "\toC0.xyz = carPaintRes.color;\n"
    "\tfloat3 carPaintN = carPaintRes.normal;\n";

constexpr std::string_view kCarbonFiberTail =
    "\t// car_paint (car_paint.cpp): carbon-fiber body/trim GTR/GGX clearcoat + procedural raindrops\n"
    "\tfloat3 carCarbonPos = float3(iTexCoord0.z, iTexCoord0.w, iTexCoord1.w);\n"
    "\tCarPaintEvalOut carPaintRes = CarPaintEvaluate(\n"
    "\t\toC0.xyz, carCarbonPos, iTexCoord1.xyz, gViewInverse(3).xyz - carCarbonPos,\n"
    "\t\tfloat3(0.08f, 0.08f, 0.08f), float3(0.0f, 0.0f, 0.0f),\n"
    "\t\t0.0f, 0.35f, 0.25f, 0.08f, 0.0f, 1.0f, iColor0.w, gInvColorExpBias.x);\n"
    "\toC0.xyz = carPaintRes.color;\n"
    "\tfloat3 carPaintN = carPaintRes.normal;\n";

constexpr std::string_view kNormalMappedPaintTail =
    "\t// car_paint (car_paint.cpp): normal-mapped & non-custom car paint GTR/GGX + procedural raindrops\n"
    "\tCarPaintEvalOut carPaintRes = CarPaintEvaluate(\n"
    "\t\toC0.xyz, iTexCoord1.xyz, iTexCoord2.xyz, gViewInverse(3).xyz - iTexCoord1.xyz,\n"
    "\t\tDL2.xyz, float3(0.0f, 0.0f, 0.0f),\n"
    "\t\tDL4.y, DL0.y, DL0.w, DL1.y, 0.0f, 1.0f, iColor0.w, gInvColorExpBias.x);\n"
    "\toC0.xyz = carPaintRes.color;\n"
    "\tfloat3 carPaintN = carPaintRes.normal;\n";

constexpr std::string_view kLowLodPaintTail =
    "\t// car_paint (car_paint.cpp): low-LOD car paint GTR/GGX + procedural raindrops\n"
    "\tCarPaintEvalOut carPaintRes = CarPaintEvaluate(\n"
    "\t\toC0.xyz, iTexCoord1.xyz, iTexCoord5.xyz, gViewInverse(3).xyz - iTexCoord1.xyz,\n"
    "\t\tDL2.xyz, float3(0.0f, 0.0f, 0.0f),\n"
    "\t\tDL4.y, DL0.y, DL0.w, DL1.y, 0.0f, 1.0f, iColor0.w, gInvColorExpBias.x);\n"
    "\toC0.xyz = carPaintRes.color;\n"
    "\tfloat3 carPaintN = carPaintRes.normal;\n";

}  // namespace

VariantTransformResult TransformCarPaintHlsl(const VariantShader& shader, std::string_view hlsl, const StageContext& ctx) {
  VariantTransformResult result;
  const auto fail = [&](std::string message) {
    result.ok = false;
    result.skip = false;
    result.hlsl.clear();
    result.error = std::move(message);
    return result;
  };
  const bool custom_paint = shader.key == kCarPaint.key;
  const bool traffic_paint = shader.key == kTrafficPaint.key;
  const bool car_glass = shader.key == kCarGlass.key;
  const bool interior_glass = shader.key == kInteriorGlass.key;
  const bool traffic_glass = shader.key == kTrafficGlass.key;
  const bool opaque_glass = shader.key == kOpaqueGlass.key;
  const bool hood_carbon = shader.name.ends_with("xCarPaintCustomizable__PS_HoodCarbonFiber");
  const bool carbon_fiber = shader.name.ends_with("xCarbonFiber__PS_CarbonFiber");
  const bool normal_mapped_paint = shader.name.ends_with("xCarPaintNormalMapped__PS_CarPaintNormalMapped") ||
                                   shader.name.ends_with("xCarPaint__PS_CarPaint");
  const bool low_lod_paint = shader.name.ends_with("xCarPaint__PS_CarPaintLowLod");
  if (!custom_paint && !traffic_paint && !car_glass && !interior_glass && !traffic_glass && !opaque_glass &&
      !hood_carbon && !carbon_fiber && !normal_mapped_paint && !low_lod_paint) {
    result.skip = true;
    result.error = "not a vehicle paint, carbon, or glass pixel shader";
    return result;
  }

  std::string text = NormalizeNewlines(hlsl);

  // 1. Declare 176-byte CarPaintConstants at ctx.constants_offset (both SPIR-V and DXIL branches).
  static constexpr ConstantMember kMembers[] = {
      {"float4", "g_CarPaintSun"},
      {"float4", "g_CarPaintLight"},
      {"float4", "g_CarPaintRain0"},
      {"float4", "g_CarPaintRain1"},
      {"float4", "g_CarPaintInvM0"},
      {"float4", "g_CarPaintInvM1"},
      {"float4", "g_CarPaintInvM2"},
      {"float4", "g_CarPaintPt0Pos"},
      {"float4", "g_CarPaintPt0Col"},
      {"float4", "g_CarPaintPt1Pos"},
      {"float4", "g_CarPaintPt1Col"},
  };
  std::string err;
  if (!DeclareConstants(text, ctx, "car_paint (src/shaderpack/variants/car_paint.cpp)", kMembers, &err)) {
    return fail("car_paint constants: " + err);
  }

  // 2. Ensure gInvColorExpBias is declared on traffic paint (the other 4 already declare it).
  if (traffic_paint && text.find("gInvColorExpBias") == std::string::npos) {
    if (!ReplaceAllExactly(text, kTrafficSpirvDl4, std::string(kTrafficSpirvDl4) + std::string(kTrafficSpirvExpBias), 1,
                           "traffic SPIR-V DL4", &err)) {
      return fail("traffic SPIR-V gInvColorExpBias declaration: " + err);
    }
    if (!ReplaceAllExactly(text, kTrafficDxilDl4, std::string(kTrafficDxilDl4) + std::string(kTrafficDxilExpBias), 1,
                           "traffic DXIL DL4", &err)) {
      return fail("traffic DXIL gInvColorExpBias declaration: " + err);
    }
  }

  // 3. Insert the GTR/GGX + raindrop helper block right before the main() entry-point attribute block.
  size_t main_at = text.find("\n#ifndef __spirv__\n[shader(\"pixel\")]\n#endif\nvoid main(");
  if (main_at == std::string::npos) {
    main_at = text.find("\n[shader(\"pixel\")]\nvoid main(");
  }
  if (main_at == std::string::npos) {
    main_at = text.find("\nvoid main(");
  }
  if (main_at == std::string::npos) {
    return fail("missing `void main(` in vehicle pixel shader");
  }
  text.insert(main_at + 1, std::string(kCarPaintHelper) + "\n");

  // 4. Insert per-shader register captures and tail evaluation.
  if (custom_paint) {
    if (!ReplaceAllExactly(text, kCustomShadowAnchor, std::string(kCustomShadowAnchor) + "\n\tfloat carPaintShadow = r1.x;", 1,
                           "custom shadow anchor", &err)) {
      return fail("custom shadow capture: " + err);
    }
    if (!ReplaceAllExactly(text, kCustomFlakeAnchor, std::string(kCustomFlakeAnchor) + "\n\tfloat3 carPaintFlake = r12.xyz;", 1,
                           "custom flake anchor", &err)) {
      return fail("custom flake capture: " + err);
    }
    if (!ReplaceAllExactly(text, kCustomAlbedoAnchor,
                           std::string(kCustomAlbedoAnchor) + "\n\tfloat3 carPaintAlbedo = float3(r7.z, r7.x, r7.y);", 1,
                           "custom albedo anchor", &err)) {
      return fail("custom albedo capture: " + err);
    }
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kCustomPaintTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "custom alpha test anchor", &err)) {
      return fail("custom tail evaluation: " + err);
    }
  } else if (traffic_paint) {
    if (!ReplaceAllExactly(text, kTrafficShadowAnchor, std::string(kTrafficShadowAnchor) + "\n\tfloat carPaintShadow = r0.w;", 1,
                           "traffic shadow anchor", &err)) {
      return fail("traffic shadow capture: " + err);
    }
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kTrafficPaintTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "traffic alpha test anchor", &err)) {
      return fail("traffic tail evaluation: " + err);
    }
  } else if (car_glass) {
    if (!ReplaceAllExactly(text, kCarGlassShadowAnchor, std::string(kCarGlassShadowAnchor) + "\n\tfloat carPaintShadow = r8.x;", 1,
                           "car glass shadow anchor", &err)) {
      return fail("car glass shadow capture: " + err);
    }
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kCarGlassTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "car glass alpha test anchor", &err)) {
      return fail("car glass tail evaluation: " + err);
    }
  } else if (interior_glass) {
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kInteriorGlassTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "interior glass alpha test anchor", &err)) {
      return fail("interior glass tail evaluation: " + err);
    }
  } else if (traffic_glass) {
    if (!ReplaceAllExactly(text, kTrafficGlassShadowAnchor,
                           std::string(kTrafficGlassShadowAnchor) + "\n\tfloat carPaintShadow = ps;", 1,
                           "traffic glass shadow anchor", &err)) {
      return fail("traffic glass shadow capture: " + err);
    }
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kTrafficGlassTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "traffic glass alpha test anchor", &err)) {
      return fail("traffic glass tail evaluation: " + err);
    }
  } else if (opaque_glass) {
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kOpaqueGlassTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "opaque glass alpha test anchor", &err)) {
      return fail("opaque glass tail evaluation: " + err);
    }
  } else if (hood_carbon) {
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kHoodCarbonTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "hood carbon alpha test anchor", &err)) {
      return fail("hood carbon tail evaluation: " + err);
    }
  } else if (carbon_fiber) {
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kCarbonFiberTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "carbon fiber alpha test anchor", &err)) {
      return fail("carbon fiber tail evaluation: " + err);
    }
  } else if (normal_mapped_paint) {
    if (!ReplaceAllExactly(text, kAlphaTestAnchor,
                           std::string(kNormalMappedPaintTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "normal-mapped paint alpha test anchor", &err)) {
      return fail("normal-mapped paint tail evaluation: " + err);
    }
  } else {
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kLowLodPaintTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "low-lod paint alpha test anchor", &err)) {
      return fail("low-lod paint tail evaluation: " + err);
    }
  }

  // 5. If composed with kFeatureGBuffer (feature 10), forward the raindrop-perturbed normal into G-buffer RT1.
  if (CountOccurrences(text, kGBufferNormalAnchor) == 1) {
    if (!ReplaceAllExactly(text, kGBufferNormalAnchor, kGBufferNormalReplacement, 1, "gbuffer normal anchor", &err)) {
      return fail("gbuffer normal handoff: " + err);
    }
  } else if (CountOccurrences(text, kGBufferFaceNormalAnchor) == 1) {
    if (!ReplaceAllExactly(text, kGBufferFaceNormalAnchor, kGBufferNormalReplacement, 1, "gbuffer face normal anchor",
                           &err)) {
      return fail("gbuffer face normal handoff: " + err);
    }
  }

  result.ok = true;
  result.hlsl = std::move(text);
  return result;
}

VariantDef MakeCarPaintVariant() {
  VariantDef def;
  def.feature = kFeatureCarPaint;
  def.name = "car_paint";
  def.version = kCarPaintVersion;
  def.needs_rpf = true;
  def.pixel_shaders = {kCarPaint, kTrafficPaint, kCarGlass, kInteriorGlass, kTrafficGlass, kOpaqueGlass};
  def.pixel_name_suffixes = {
      "xCarPaintCustomizable__PS_HoodCarbonFiber",
      "xCarbonFiber__PS_CarbonFiber",
      "xCarPaintNormalMapped__PS_CarPaintNormalMapped",
      "xCarPaint__PS_CarPaint",
      "xCarPaint__PS_CarPaintLowLod",
  };
  def.transform = TransformCarPaintHlsl;
  return def;
}

}  // namespace larecomp::shaderpack
