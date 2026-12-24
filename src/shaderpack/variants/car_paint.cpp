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
//   g_CarPaintPt0Col   : xyz = dynamic point light 0 linear RGB radiance, w = rain_density (0.1..2.5)
//   g_CarPaintPt1Pos   : xyz = dynamic point light 1 world pos, w = invRange (0 = off)
//   g_CarPaintPt1Col   : xyz = dynamic point light 1 linear RGB radiance, w = rain_static (0.0..2.0)

static const float kCarPaintPi = 3.14159265f;

float CarPaintHash12(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031f);
    p3 += dot(p3, p3.yzx + 33.33f);
    return frac((p3.x + p3.y) * p3.z);
}

float2 CarPaintHash22(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * float3(0.1031f, 0.1030f, 0.0973f));
    p3 += dot(p3, p3.yzx + 33.33f);
    return frac((p3.xx + p3.yz) * p3.zy);
}

// Single-layer animated static raindrop beads on a 2D surface panel.
// Each cell has an independent organic pop-in / swell / fade-out lifecycle driven by game-clock timeS.
float CarRainStaticLayer(float2 uv, float scale, float amount, float timeS, float seed)
{
    // Subtle non-periodic domain warp breaks up any regular grid tiling across large panels/windshields.
    float2 warp = float2(sin(uv.y * 3.1f + seed * 2.3f), cos(uv.x * 2.7f + seed * 4.1f)) * 0.025f;
    float2 gv = (uv + warp) * scale;
    float2 id = floor(gv);
    float2 f = frac(gv) - 0.5f;
    float2 rnd = CarPaintHash22(id + seed);
    float appear = CarPaintHash12(id * 1.37f + seed * 7.13f);
    if (appear > amount) return 0.0f;

    // Animated per-droplet lifecycle (materializes, swells, gently shifts, evaporates; freezes when timeS stops).
    float rate = lerp(0.32f, 0.72f, rnd.y);
    float tCycle = timeS * rate + appear * 6.17f + rnd.x * 3.71f;
    float phase = frac(tCycle);
    float life = smoothstep(0.0f, 0.14f, phase) * smoothstep(1.0f, 0.72f, phase);
    if (life <= 0.01f) return 0.0f;

    // Cycle cell center per lifecycle generation + gentle downward micro-slip as droplet swells.
    float gen = floor(tCycle);
    float2 rndGen = CarPaintHash22(id + gen * 19.31f + seed);
    float2 center = (rndGen - 0.5f) * 0.58f + float2(0.0f, phase * 0.08f);
    float2 d = f - center;
    float r = lerp(0.085f, 0.21f, rndGen.x) * lerp(0.65f, 1.0f, saturate((amount - appear) * 3.0f)) * lerp(0.60f, 1.05f, life);
    float distSq = dot(d, d);
    float rSq = r * r;
    if (distSq >= rSq) return 0.0f;
    float h = sqrt(max(0.0f, 1.0f - distSq / max(rSq, 1e-6f)));
    return h * h * (3.0f - 2.0f * h) * life;
}

// Running raindrop layer flowing strictly DOWNWARD (+uv.y = -objPos.y) with sinusoidal wobble,
// leading teardrop head at bottom (+f.y), trailing wet streak above (-f.y), and wake bead absorption.
// Returns float3(headHeight, trailWetness, wakeClearMask).
float3 CarRainRunningLayer(float2 uv, float timeS, float scale, float amount, float seed)
{
    // Gentle low-frequency warp prevents visible column/row tiling on hoods and windshields.
    float2 warpedUv = uv + float2(sin(uv.y * 2.1f + seed * 1.7f) * 0.045f, cos(uv.x * 1.9f + seed * 2.9f) * 0.035f);
    float2 aspect = float2(scale, scale * 0.22f);
    float2 gv = warpedUv * aspect;
    float2 colId = floor(float2(gv.x, 0.0f));
    float colRnd = CarPaintHash12(colId + seed * 13.7f);
    if (colRnd > saturate(amount * 1.15f)) return float3(0.0f, 0.0f, 0.0f);

    float speed = lerp(0.45f, 1.15f, frac(colRnd * 17.3f));
    float yShift = timeS * speed + colRnd * 37.0f;
    // Subtract yShift so constant phase moves toward LARGER gv.y (= LOWER objPos.y = DOWNWARD).
    float yMoved = gv.y - yShift;
    float yCell = floor(yMoved);
    float2 cellId = float2(colId.x, yCell);
    float2 rnd = CarPaintHash22(cellId + seed * 3.1f);
    if (rnd.y > saturate(amount * 1.25f)) return float3(0.0f, 0.0f, 0.0f);

    float2 f = float2(frac(gv.x) - 0.5f, frac(yMoved) - 0.5f);
    float wobble = sin(gv.y * 5.2f + rnd.x * 19.0f) * 0.15f;
    float xOff = (rnd.x - 0.5f) * 0.46f + wobble;
    float dx = f.x - xOff;

    // Leading teardrop head near bottom of cell (+f.y ~ +0.24).
    float headY = 0.24f + (rnd.y - 0.5f) * 0.16f;
    float2 hd = float2(dx * 1.15f, (f.y - headY) * 2.4f);
    float headR = lerp(0.14f, 0.22f, rnd.x);
    float head = saturate(1.0f - dot(hd, hd) / max(headR * headR, 1e-6f));
    head = head * head;

    // Wet trail behind (ABOVE) the head (f.y < headY).
    float behind = smoothstep(headY + 0.02f, headY - 0.06f, f.y) * smoothstep(-0.50f, headY - 0.05f, f.y);
    float trailW = lerp(0.045f, 0.095f, rnd.x) * lerp(1.0f, 0.45f, saturate((headY - f.y) * 1.5f));
    float trail = behind * exp(-(dx * dx) / max(trailW * trailW, 1e-5f));

    // Residual micro-beads left inside the wake above the head.
    float microY = frac((headY - f.y) * 5.5f) - 0.5f;
    float micro = behind * saturate(1.0f - (dx * dx * 85.0f + microY * microY * 18.0f)) * 0.45f;

    float wake = saturate(behind * smoothstep(trailW * 2.2f, trailW * 0.5f, abs(dx)));
    return float3(max(head, micro), trail, wake);
}

// Combined triplanar raindrop field in MCLA car-body object space (Y-up, Z-forward).
// Returns float2(heightMask, wetTrail).
float2 CarRainTriplanar(float3 objPos, float3 objN, float3 worldN, float amount, float timeS, float runningAmt, float sizeScale, bool isGlass)
{
    // Lower doors, curved fenders, and side skirts curve inward (worldN.y down to -0.45);
    // only mask out the flat chassis underbody/belly (worldN.y < -0.78).
    float upward = isGlass ? 1.0f : smoothstep(-0.78f, -0.30f, worldN.y);
    if (upward <= 0.001f || amount <= 0.001f) return float2(0.0f, 0.0f);

    float density = max(g_CarPaintPt0Col.w, 0.05f);
    float staticGain = max(g_CarPaintPt1Col.w, 0.0f);
    float effAmt = saturate(amount * density);

    float3 an = abs(objN);
    float3 w = pow(max(an, 1e-4f), 4.0f);
    w /= max(w.x + w.y + w.z, 1e-4f);

    float invSize = rcp(max(sizeScale, 0.15f));
    float staticScale1 = 22.0f * invSize;
    float staticScale2 = 37.3f * invSize;
    float runScale1 = 9.5f * invSize;
    float runScale2 = 15.7f * invSize;

    // Sides (w.x): flow straight down -Y (+uv.y = -objPos.y).
    float2 uvX = float2(objPos.z, -objPos.y);
    // Front/rear bumpers & sloped windshields (w.z): flow straight down -Y (+uv.y = -objPos.y).
    float2 uvZ = float2(objPos.x, -objPos.y);
    // Roof/hood/trunk (w.y): static animated beads + gentle runoff outward along +/-Z (masked to top-facing).
    float flowZ = (objPos.z >= 0.0f) ? 1.0f : -1.0f;
    float2 uvY = float2(objPos.x, objPos.z * flowZ);
    float topMask = isGlass ? 1.0f : smoothstep(-0.15f, 0.18f, objN.y);

    float sx1 = CarRainStaticLayer(uvX, staticScale1, effAmt, timeS, 1.1f) * staticGain;
    float sx2 = CarRainStaticLayer(uvX, staticScale2, effAmt * 0.85f, timeS, 5.7f) * staticGain;
    float3 rx1 = CarRainRunningLayer(uvX, timeS, runScale1, effAmt * runningAmt, 2.3f);
    float3 rx2 = CarRainRunningLayer(uvX + float2(0.37f, 0.19f), timeS * 0.82f, runScale2, effAmt * runningAmt * 0.75f, 8.9f);
    float3 rx = max(rx1, rx2);

    float sz1 = CarRainStaticLayer(uvZ, staticScale1, effAmt, timeS, 3.3f) * staticGain;
    float sz2 = CarRainStaticLayer(uvZ, staticScale2, effAmt * 0.85f, timeS, 7.9f) * staticGain;
    float3 rz1 = CarRainRunningLayer(uvZ, timeS, runScale1, effAmt * runningAmt, 4.7f);
    float3 rz2 = CarRainRunningLayer(uvZ + float2(0.29f, 0.43f), timeS * 0.82f, runScale2, effAmt * runningAmt * 0.75f, 12.1f);
    float3 rz = max(rz1, rz2);

    float sy1 = CarRainStaticLayer(uvY, staticScale1 * 1.1f, effAmt, timeS, 9.1f) * topMask * staticGain;
    float sy2 = CarRainStaticLayer(uvY, staticScale2 * 1.1f, effAmt * 0.85f, timeS, 11.3f) * topMask * staticGain;
    float3 ry = CarRainRunningLayer(uvY, timeS * 0.35f, runScale1 * 1.1f, effAmt * runningAmt * 0.45f, 6.1f) * topMask;

    float hX = saturate(max(max(sx1, sx2 * 0.72f) * (1.0f - rx.z * 0.85f), rx.x));
    float hZ = saturate(max(max(sz1, sz2 * 0.72f) * (1.0f - rz.z * 0.85f), rz.x));
    float hY = saturate(max(max(sy1, sy2 * 0.72f) * (1.0f - ry.z * 0.85f), ry.x));

    float heightMask = (hX * w.x + hY * w.y + hZ * w.z) * upward;
    float wetTrail = saturate((rx.y * w.x + ry.y * w.y + rz.y * w.z) * upward);
    return float2(heightMask, wetTrail);
}

// Mikkelsen (2020) tangent-less surface-gradient normal perturbation from scalar height mask.
float3 CarRainBumpNormal(float3 worldN, float3 worldPos, float mask, float bumpStrength, float viewDist)
{
    float distFade = smoothstep(42.0f, 10.0f, viewDist);
    float strength = bumpStrength * distFade;
    if (strength <= 1e-4f) return worldN;

    float3 dPosX = ddx(worldPos);
    float3 dPosY = ddy(worldPos);
    float3 r1 = cross(dPosY, worldN);
    float3 r2 = cross(worldN, dPosX);
    float det = dot(dPosX, r1);
    if (abs(det) < 1e-10f) return worldN;

    float dMaskX = ddx(mask);
    float dMaskY = ddy(mask);
    float3 surfGrad = sign(det) * (dMaskX * r1 + dMaskY * r2) / max(abs(det), 1e-10f);
    float gradLen = length(surfGrad);
    if (gradLen > 28.0f) surfGrad *= (28.0f / gradLen);
    return normalize(worldN - surfGrad * (strength * 0.055f));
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
    float distFade = smoothstep(38.0f, 6.0f, viewDist);
    if (rainMask.x > 0.01f || rainMask.y > 0.02f)
    {
        // Translucent backlit water beads on glass: never add dark opaque alpha (which creates black dots
        // on alpha-blended interior windows). Instead add bright sky-refracted sheen + gentle translucent alpha.
        float domeSky = saturate((N.y - worldN.y) * 3.2f + rainMask.x * 0.35f);
        float fres = pow(1.0f - saturate(dot(N, V)), 2.5f);
        float glint = (domeSky * 0.42f + fres * rainMask.x * 0.45f + rainMask.y * 0.10f) * distFade;
        res.xyz += glint * float3(0.88f, 0.93f, 1.00f) * invColorExpBias;
        if (!flipForInterior)
        {
            res.w = saturate(res.w + (rainMask.x * 0.10f + rainMask.y * 0.04f) * distFade);
        }
        else
        {
            // On alpha-blended cockpit interior glass, keep alpha strictly proportional to bright sheen
            // so droplets glisten cleanly over both sky and bright street signs without blackening.
            res.w = saturate(res.w + saturate(glint * 0.45f) * 0.14f);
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
  if (!custom_paint && !traffic_paint && !car_glass && !interior_glass && !traffic_glass && !opaque_glass) {
    result.skip = true;
    result.error = "not a vehicle paint or glass pixel shader";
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
  } else {
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kOpaqueGlassTail) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "opaque glass alpha test anchor", &err)) {
      return fail("opaque glass tail evaluation: " + err);
    }
  }

  // 5. If composed with kFeatureGBuffer (feature 10), forward the raindrop-perturbed normal into G-buffer RT1.
  if (CountOccurrences(text, kGBufferNormalAnchor) == 1) {
    if (!ReplaceAllExactly(text, kGBufferNormalAnchor, kGBufferNormalReplacement, 1, "gbuffer normal anchor", &err)) {
      return fail("gbuffer normal handoff: " + err);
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
  def.transform = TransformCarPaintHlsl;
  return def;
}

}  // namespace larecomp::shaderpack
