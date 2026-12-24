// LARecomp shader pack builder -- variants "car_paint" and "car_rain_vs" (see car_paint.h).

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

// Shared end-of-shader anchors (present in both custom and traffic, untouched by car_selfrefl and gbuffer):
constexpr std::string_view kAlphaTestAnchor = "[branch] if (g_SpecConstants() & SPEC_CONSTANT_ALPHA_TEST)";
constexpr std::string_view kGBufferNormalAnchor = "oC1 = GbRt1Encode(gbN);";
constexpr std::string_view kGBufferNormalReplacement = "oC1 = GbRt1Encode(carPaintN);";

// ---- Vertex shader anchors -------------------------------------------------------------------------------
constexpr std::string_view kCustomVsName = "xCarPaintCustomizable__VS_CarPaint";
constexpr std::string_view kCustomVsAnchor = "\n\tr0.x = dot(gCarMtxBuffer(2 + a0).zxyw, r2.xyzw);\n";
constexpr std::string_view kCustomVsExport =
    "\t// car_rain_vs (car_paint.cpp): car-body object-space position & normal after gCarMtxBuffer skinning\n"
    "\toTexCoord13 = float4(r0.y, r0.w, r0.x, 1.0f);\n"
    "\toTexCoord14 = float4(normalize(float3(r6.w, r6.z, r6.y) + 1e-6f), 1.0f);\n";

constexpr std::string_view kTrafficVsName = "xAmbientCarPaint__VSAmbientCarPaint";
constexpr std::string_view kTrafficVsAnchor = "\n\tr8.z = dot(gCarMtxBuffer(2 + a0).zxyw, r5.xyzw);\n";
constexpr std::string_view kTrafficVsExport =
    "\t// car_rain_vs (car_paint.cpp): car-body object-space position & normal after gCarMtxBuffer skinning\n"
    "\toTexCoord13 = float4(r8.xyz, 1.0f);\n"
    "\toTexCoord14 = float4(normalize(r6.xyz + 1e-6f), 1.0f);\n";

// ---- HLSL helper library (GTR/GGX specular + object-space triplanar raindrops) ---------------------------
// Ported from RealityFX (gtav-legacy rfx_ggx.hlsl + gtaiv-ce rfx_iv_vrain.glsl) and adapted for MCLA's
// Y-up / Z-forward vehicle space, DL0..DL4 paint material model, and EDRAM color exponent bias.
constexpr std::string_view kCarPaintHelper = R"HLSL(// LARecomp variant car_paint (src/shaderpack/variants/car_paint.cpp):
// Paint-aware GTR/GGX sun & moon specular + procedural object-space triplanar raindrops.
// Constants (64 bytes, 4 x float4):
//   g_CarPaintSun   : xyz = light dir (toward sun/moon, normalized), w = ggx_strength
//   g_CarPaintLight : xyz = light radiance color (linear), w = gtr_gamma (2.0 = GGX)
//   g_CarPaintRain0 : x = rain_amount (0..1), y = rain_time_s, z = rain_running, w = rain_bump
//   g_CarPaintRain1 : x = rain_size, y = flake_spec, z = wet_gloss, w = debug_view (0..3)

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

// Single-layer static raindrop beads on a 2D surface panel.
float CarRainStaticLayer(float2 uv, float scale, float amount, float seed)
{
    float2 gv = uv * scale;
    float2 id = floor(gv);
    float2 f = frac(gv) - 0.5f;
    float2 rnd = CarPaintHash22(id + seed);
    float appear = CarPaintHash12(id * 1.37f + seed * 7.13f);
    if (appear > amount) return 0.0f;

    float2 center = (rnd - 0.5f) * 0.56f;
    float2 d = f - center;
    float r = lerp(0.08f, 0.21f, rnd.x) * lerp(0.65f, 1.0f, saturate((amount - appear) * 3.0f));
    float distSq = dot(d, d);
    float rSq = r * r;
    if (distSq >= rSq) return 0.0f;
    // Spherical-cap dome profile for crisp surface-gradient normal bending.
    float h = sqrt(max(0.0f, 1.0f - distSq / max(rSq, 1e-6f)));
    return h * h * (3.0f - 2.0f * h);
}

// Running raindrop layer with sinusoidal wobble, teardrop head, trailing wet streak, and wake clearing.
// Returns float3(headHeight, trailWetness, wakeClearMask).
float3 CarRainRunningLayer(float2 uv, float timeS, float scale, float amount, float seed)
{
    float2 aspect = float2(scale, scale * 0.24f);
    float2 gv = uv * aspect;
    float2 colId = floor(float2(gv.x, 0.0f));
    float colRnd = CarPaintHash12(colId + seed * 13.7f);
    // Only a subset of columns carry active streaks, scaling with rain amount.
    if (colRnd > saturate(amount * 1.15f)) return float3(0.0f, 0.0f, 0.0f);

    float speed = lerp(0.55f, 1.25f, frac(colRnd * 17.3f));
    float yShift = timeS * speed + colRnd * 37.0f;
    float yCell = floor(gv.y + yShift);
    float2 cellId = float2(colId.x, yCell);
    float2 rnd = CarPaintHash22(cellId + seed * 3.1f);
    if (rnd.y > saturate(amount * 1.25f)) return float3(0.0f, 0.0f, 0.0f);

    float2 f = float2(frac(gv.x) - 0.5f, frac(gv.y + yShift) - 0.5f);
    // Gentle wobble as the drop runs down the panel.
    float wobble = sin((gv.y + yShift) * 6.28318f + rnd.x * 19.0f) * 0.14f;
    float xOff = (rnd.x - 0.5f) * 0.42f + wobble;
    float dx = f.x - xOff;

    // Teardrop head near bottom of cell (f.y ~ -0.25).
    float headY = -0.22f + (rnd.y - 0.5f) * 0.16f;
    float2 hd = float2(dx * 1.15f, (f.y - headY) * 2.4f);
    float headR = lerp(0.14f, 0.22f, rnd.x);
    float head = saturate(1.0f - dot(hd, hd) / max(headR * headR, 1e-6f));
    head = head * head;

    // Wet trail behind the head (f.y > headY).
    float behind = smoothstep(headY - 0.02f, headY + 0.06f, f.y) * smoothstep(0.50f, headY + 0.05f, f.y);
    float trailW = lerp(0.05f, 0.10f, rnd.x) * lerp(1.0f, 0.45f, saturate((f.y - headY) * 1.5f));
    float trail = behind * exp(-(dx * dx) / max(trailW * trailW, 1e-5f));

    // Tiny residual micro-beads left inside the trail.
    float microY = frac((f.y - headY) * 6.0f) - 0.5f;
    float micro = behind * saturate(1.0f - (dx * dx * 85.0f + microY * microY * 18.0f)) * 0.45f;

    float wake = saturate(behind * smoothstep(trailW * 2.2f, trailW * 0.5f, abs(dx)));
    return float3(max(head, micro), trail, wake);
}

// Combined triplanar raindrop field on MCLA car-body object space (Y-up, Z-forward).
// Returns float2(heightMask, wetTrail).
float2 CarRainTriplanar(float3 objPos, float3 objN, float3 worldN, float amount, float timeS, float runningAmt, float sizeScale)
{
    float upward = smoothstep(-0.35f, 0.12f, worldN.y);
    if (upward <= 0.001f || amount <= 0.001f) return float2(0.0f, 0.0f);

    float3 an = abs(objN);
    float3 w = pow(max(an, 1e-4f), 4.0f);
    w /= max(w.x + w.y + w.z, 1e-4f);

    float invSize = rcp(max(sizeScale, 0.25f));
    float staticScale1 = 26.0f * invSize;
    float staticScale2 = 46.0f * invSize;
    float runScale = 11.0f * invSize;

    // Sides (w.x): flow straight down -Y.
    float2 uvX = float2(objPos.z, -objPos.y);
    // Front/rear bumpers (w.z): flow straight down -Y.
    float2 uvZ = float2(objPos.x, -objPos.y);
    // Roof/hood/trunk (w.y): static beads + gentle runoff outward along +/-Z (masked to top-facing).
    float flowZ = (objPos.z >= 0.0f) ? -1.0f : 1.0f;
    float2 uvY = float2(objPos.x, objPos.z * flowZ);
    float topMask = smoothstep(-0.05f, 0.25f, objN.y);

    float sx1 = CarRainStaticLayer(uvX, staticScale1, amount, 1.1f);
    float sx2 = CarRainStaticLayer(uvX, staticScale2, amount * 0.85f, 5.7f);
    float3 rx = CarRainRunningLayer(uvX, timeS, runScale, amount * runningAmt, 2.3f);

    float sz1 = CarRainStaticLayer(uvZ, staticScale1, amount, 3.3f);
    float sz2 = CarRainStaticLayer(uvZ, staticScale2, amount * 0.85f, 7.9f);
    float3 rz = CarRainRunningLayer(uvZ, timeS, runScale, amount * runningAmt, 4.7f);

    float sy1 = CarRainStaticLayer(uvY, staticScale1 * 1.1f, amount, 9.1f) * topMask;
    float sy2 = CarRainStaticLayer(uvY, staticScale2 * 1.1f, amount * 0.85f, 11.3f) * topMask;
    float3 ry = CarRainRunningLayer(uvY, timeS * 0.35f, runScale * 1.1f, amount * runningAmt * 0.45f, 6.1f) * topMask;

    // Running drop wake absorbs static beads behind it (RealityFX bead absorption).
    float hX = max(max(sx1, sx2 * 0.7f) * (1.0f - rx.z * 0.85f), rx.x);
    float hZ = max(max(sz1, sz2 * 0.7f) * (1.0f - rz.z * 0.85f), rz.x);
    float hY = max(max(sy1, sy2 * 0.7f) * (1.0f - ry.z * 0.85f), ry.x);

    float heightMask = (hX * w.x + hY * w.y + hZ * w.z) * upward;
    float wetTrail = saturate((rx.y * w.x + ry.y * w.y + rz.y * w.z) * upward);
    return float2(heightMask, wetTrail);
}

// Mikkelsen (2020) tangent-less surface-gradient normal perturbation from scalar height mask.
float3 CarRainBumpNormal(float3 worldN, float3 worldPos, float mask, float bumpStrength, float viewDist)
{
    float distFade = smoothstep(38.0f, 10.0f, viewDist);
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
    // Clamp gradient magnitude so grazing edges never explode or flip the normal.
    float gradLen = length(surfGrad);
    if (gradLen > 24.0f) surfGrad *= (24.0f / gradLen);
    return normalize(worldN - surfGrad * (strength * 0.045f));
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
    // Silhouette anti-sparkle fade from rfx_ggx.hlsl.
    float facing = smoothstep(0.0f, 0.08f, dot(N, V));
    return (D * Vis * NoL * facing) * F;
}

struct CarPaintEvalOut
{
    float3 color;
    float3 normal;
};

// Full paint-aware GTR/GGX + raindrop evaluation for both custom and traffic car paint.
CarPaintEvalOut CarPaintEvaluate(
    float3 baseColorOut,
    float3 worldPos,
    float3 worldNIn,
    float3 viewVecIn,
    float4 objPosIn,
    float4 objNIn,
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

    // 1. Procedural object-space triplanar raindrops (active during rainy weather / F4 override).
    float rainAmount = saturate(g_CarPaintRain0.x);
    float2 rainMask = float2(0.0f, 0.0f);
    float3 N = worldN;
    [branch] if (rainAmount > 0.001f && objPosIn.w > 0.5f)
    {
        float3 objN = normalize(objNIn.xyz + 1e-6f);
        rainMask = CarRainTriplanar(objPosIn.xyz, objN, worldN, rainAmount, g_CarPaintRain0.y, g_CarPaintRain0.z, g_CarPaintRain1.x);
        N = CarRainBumpNormal(worldN, worldPos, rainMask.x, g_CarPaintRain0.w, viewDist);
    }
    res.normal = N;

    // 2. Classify MCLA paint finish from live DL0/DL1/DL4 + vinyl alpha.
    // Matte: low DL0.y (< 0.25), flakeAmp ~ 0.
    // Gloss: high DL0.y, flakeAmp ~ 0.
    // Metallic / Pearlescent / Sparkle: high DL0.y, flakeAmp > 0 (suppressed under vinyl decals).
    float specGloss = saturate(specIntensity);
    float clearcoatMask = smoothstep(0.18f, 0.55f, specGloss);
    float flakeMask = saturate(abs(flakeAmp) * 4.0f) * (1.0f - saturate(vinylAlpha));
    float wetness = saturate(rainAmount * 0.45f + rainMask.y * 0.55f + rainMask.x * 0.35f) * g_CarPaintRain1.z;

    // Derive roughness from MCLA's DL0.w specular exponent (higher power = tighter lobe).
    float powerNorm = saturate((specPower - 4.0f) / 48.0f);
    float coatRough = lerp(0.14f, 0.055f, powerNorm);
    coatRough = lerp(coatRough, 0.042f, wetness * 0.65f);
    float matteRough = lerp(0.54f, 0.34f, powerNorm);
    matteRough = lerp(matteRough, 0.20f, wetness * 0.70f);
    float flakeRough = lerp(0.32f, 0.18f, powerNorm);

    // Subtle wet darkening along raindrop streaks & wet film (physically darker porous/matte & wet clearcoat).
    float3 outColor = baseColorOut;
    if (wetness > 0.001f)
    {
        float darkAmt = lerp(0.14f, 0.06f, clearcoatMask);
        outColor *= lerp(1.0f, 1.0f - darkAmt, wetness);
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

        // Base/matte or clearcoat dielectric lobe.
        float f0Scalar = clamp(fresnelF0, 0.03f, 0.09f);
        float3 coatF0 = float3(f0Scalar, f0Scalar, f0Scalar);
        // When wet, even matte paint develops a thin water-film specular sheen (IOR 1.33 -> F0 = 0.02).
        float effectiveCoat = max(clearcoatMask, wetness * 0.75f);
        float primaryRough = lerp(matteRough, coatRough, effectiveCoat);
        float primaryGain = lerp(0.35f, 1.0f, effectiveCoat);
        float3 primaryLobe = CarPaintGtrLobe(N, V, L, primaryRough, coatF0, gtrGamma) * primaryGain;

        // Raindrop bead glint boost: sharp water dome highlight on droplets.
        float3 dropLobe = float3(0.0f, 0.0f, 0.0f);
        if (rainMask.x > 0.02f)
        {
            dropLobe = CarPaintGtrLobe(N, V, L, 0.045f, float3(0.035f, 0.035f, 0.035f), 2.0f) * (rainMask.x * 0.85f);
        }

        // Secondary metallic / pearlescent / sparkle flake-perturbed tinted lobe.
        float3 flakeLobe = float3(0.0f, 0.0f, 0.0f);
        float flakeBoost = flakeMask * g_CarPaintRain1.y;
        if (flakeBoost > 0.01f)
        {
            float3 Nf = normalize(N + flakeRaw * (abs(flakeAmp) * 0.55f));
            float3 metalTint = lerp(float3(0.85f, 0.85f, 0.85f), saturate(paintAlbedo * 1.35f + 0.15f), 0.75f);
            flakeLobe = CarPaintGtrLobe(Nf, V, L, flakeRough, metalTint * 0.35f, 2.0f) * (flakeBoost * 0.90f);
        }

        specAdd = (primaryLobe + dropLobe + flakeLobe) * lightCol * (ggxStrength * shadowFactor);
        // Soft highlight safety clamp in EDRAM units to avoid NaN/firefly blowouts at extreme angles.
        specAdd = min(specAdd, float3(12.0f, 12.0f, 12.0f) * max(invColorExpBias, 0.0625f));
        outColor += specAdd;
    }

    // 4. Optional F4 debug visualizations.
    float debugMode = g_CarPaintRain1.w;
    [branch] if (debugMode > 0.5f)
    {
        float scale = max(invColorExpBias, 0.0625f);
        if (debugMode < 1.5f)
        {
            // Debug 1: Raindrop height (R), wet trail (G), upward mask (B).
            outColor = float3(rainMask.x, rainMask.y, smoothstep(-0.35f, 0.12f, worldN.y) * 0.25f) * scale;
        }
        else if (debugMode < 2.5f)
        {
            // Debug 2: Paint classification (R = matte, G = metallic/flake, B = clearcoat).
            outColor = float3(1.0f - clearcoatMask, flakeMask, clearcoatMask) * scale;
        }
        else
        {
            // Debug 3: Isolated GTR/GGX specular contribution.
            outColor = specAdd;
        }
    }

    res.color = outColor;
    return res;
}
)HLSL";

// Custom PS_CarPaint tail call inserted right before ALPHA_TEST / applyBlendPremult.
constexpr std::string_view kCustomTailCall =
    "\t// car_paint (car_paint.cpp): paint-aware GTR/GGX sun/moon specular + procedural raindrops\n"
    "\tCarPaintEvalOut carPaintRes = CarPaintEvaluate(\n"
    "\t\toC0.xyz, iTexCoord1.xyz, iTexCoord2.xyz, iTexCoord6.xyz,\n"
    "\t\tiTexCoord13, iTexCoord14, carPaintAlbedo, carPaintFlake,\n"
    "\t\tDL4.y, DL0.y, DL0.w, DL1.y, r9.w, carPaintShadow, iTexCoord4.w, gInvColorExpBias.x);\n"
    "\toC0.xyz = carPaintRes.color;\n"
    "\tfloat3 carPaintN = carPaintRes.normal;\n";

// Traffic PSAmbientCarPaint tail call inserted right before ALPHA_TEST / applyBlendPremult.
constexpr std::string_view kTrafficTailCall =
    "\t// car_paint (car_paint.cpp): paint-aware GTR/GGX sun/moon specular + procedural raindrops\n"
    "\tCarPaintEvalOut carPaintRes = CarPaintEvaluate(\n"
    "\t\toC0.xyz, iTexCoord0.xyz, iTexCoord1.xyz, iTexCoord4.xyz,\n"
    "\t\tiTexCoord13, iTexCoord14, r6.xzy, float3(0.0f, 0.0f, 0.0f),\n"
    "\t\t0.0f, DL0.y, DL0.w, 0.045f, 0.0f, carPaintShadow, 1.0f, gInvColorExpBias.x);\n"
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
  const bool custom = shader.key == kCarPaint.key;
  const bool traffic = shader.key == kTrafficPaint.key;
  if (!custom && !traffic) {
    result.skip = true;
    result.error = "not a car paint pixel shader";
    return result;
  }

  std::string text = NormalizeNewlines(hlsl);

  // 1. Declare 64-byte CarPaintConstants at ctx.constants_offset (both SPIR-V and DXIL branches).
  static constexpr ConstantMember kMembers[] = {
      {"float4", "g_CarPaintSun"},
      {"float4", "g_CarPaintLight"},
      {"float4", "g_CarPaintRain0"},
      {"float4", "g_CarPaintRain1"},
  };
  std::string err;
  if (!DeclareConstants(text, ctx, "car_paint (src/shaderpack/variants/car_paint.cpp)", kMembers, &err)) {
    return fail("car_paint constants: " + err);
  }

  // 2. Ensure gInvColorExpBias is declared on traffic paint (custom already has it; car_selfrefl may already have added it on traffic).
  if (traffic && text.find("gInvColorExpBias") == std::string::npos) {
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
    return fail("missing `void main(` in car paint pixel shader");
  }
  text.insert(main_at + 1, std::string(kCarPaintHelper) + "\n");

  // 4. Insert register captures and tail evaluation.
  if (custom) {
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
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kCustomTailCall) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "custom alpha test anchor", &err)) {
      return fail("custom tail evaluation: " + err);
    }
  } else {
    if (!ReplaceAllExactly(text, kTrafficShadowAnchor, std::string(kTrafficShadowAnchor) + "\n\tfloat carPaintShadow = r0.w;", 1,
                           "traffic shadow anchor", &err)) {
      return fail("traffic shadow capture: " + err);
    }
    if (!ReplaceAllExactly(text, kAlphaTestAnchor, std::string(kTrafficTailCall) + "\t" + std::string(kAlphaTestAnchor), 1,
                           "traffic alpha test anchor", &err)) {
      return fail("traffic tail evaluation: " + err);
    }
  }

  // 5. If composed with kFeatureGBuffer (feature 10), forward the raindrop-perturbed normal into G-buffer RT1
  // so deferred street-lamp/headlight/neon GGX and SSR reflect the droplets too.
  if (CountOccurrences(text, kGBufferNormalAnchor) == 1) {
    if (!ReplaceAllExactly(text, kGBufferNormalAnchor, kGBufferNormalReplacement, 1, "gbuffer normal anchor", &err)) {
      return fail("gbuffer normal handoff: " + err);
    }
  }

  // Self-checks.
  if (CountOccurrences(text, "CarPaintEvaluate(") != 2) {
    return fail("expected CarPaintEvaluate definition + single call site");
  }
  result.ok = true;
  result.hlsl = std::move(text);
  return result;
}

VariantTransformResult TransformCarRainVsHlsl(const VariantShader& shader, std::string_view hlsl, const StageContext& ctx) {
  VariantTransformResult result;
  const auto fail = [&](std::string message) {
    result.ok = false;
    result.skip = false;
    result.hlsl.clear();
    result.error = std::string(shader.name) + ": " + std::move(message);
    return result;
  };
  const bool custom = shader.name == kCustomVsName;
  const bool traffic = shader.name == kTrafficVsName;
  if (!custom && !traffic) {
    result.skip = true;
    result.error = "not a car paint vertex shader";
    return result;
  }
  if (ctx.constants_bytes != 0) {
    return fail("car_rain_vs has no constants block");
  }

  std::string text = NormalizeNewlines(hlsl);

  // Confirm TEXCOORD13 and TEXCOORD14 are free outputs only initialized to 0.0.
  if (CountOccurrences(text, "out float4 oTexCoord13 : TEXCOORD13") != 1 ||
      CountOccurrences(text, "oTexCoord13 = 0.0;") != 1 ||
      CountOccurrences(text, "oTexCoord13") != 2) {
    return fail("TEXCOORD13 is not a free vertex output");
  }
  if (CountOccurrences(text, "out float4 oTexCoord14 : TEXCOORD14") != 1 ||
      CountOccurrences(text, "oTexCoord14 = 0.0;") != 1 ||
      CountOccurrences(text, "oTexCoord14") != 2) {
    return fail("TEXCOORD14 is not a free vertex output");
  }

  const std::string_view anchor = custom ? kCustomVsAnchor : kTrafficVsAnchor;
  const std::string_view payload = custom ? kCustomVsExport : kTrafficVsExport;
  std::string err;
  if (!ReplaceAllExactly(text, anchor, std::string(anchor) + std::string(payload), 1, "car_rain_vs anchor", &err)) {
    return fail("car_rain_vs export: " + err);
  }
  if (CountOccurrences(text, "oTexCoord13 = float4(") != 1 || CountOccurrences(text, "oTexCoord14 = float4(") != 1) {
    return fail("expected single oTexCoord13/oTexCoord14 export");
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
  def.pixel_shaders = {kCarPaint, kTrafficPaint};
  def.transform = TransformCarPaintHlsl;
  return def;
}

VariantDef MakeCarRainVsVariant() {
  VariantDef def;
  def.feature = kFeatureCarRainVs;
  def.name = "car_rain_vs";
  def.version = kCarRainVsVersion;
  def.needs_rpf = true;
  def.pixel_name_suffixes = {std::string(kCustomVsName), std::string(kTrafficVsName)};
  def.transform = TransformCarRainVsHlsl;
  return def;
}

}  // namespace larecomp::shaderpack
