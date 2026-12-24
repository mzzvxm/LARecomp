// LARecomp shader pack builder -- variant "pom" (see pom.h).

#include "shaderpack/variants/pom.h"

#include <array>
#include <string>
#include <string_view>
#include <utility>

#include "shaderpack/pack_format.h"
#include "shaderpack/variants/stage_constants.h"
#include "shaderpack/variants/text_edit.h"

namespace larecomp::shaderpack {

using namespace textedit;

namespace {

enum class PomKind : uint8_t {
  kRoad,          // xCityRoad / xCityTunnelRoad (2-ch Diffuse .x=grey, .y=spec + PuddleSampler)
  kHeightSpec,    // xCityRiverRoad / xCityGroundGrime / xCityGroundDecalGrime / xCityGroundGrimeDecal
  kSidewalk,      // xCitySidewalk (RGB Diffuse + spec .w)
  kTerrain,       // xCityTerrain (ChannelMap + 3x DiffuseA/B/C + 3x NormalA/B/C)
  kGrass,         // xCityGrass (ChannelMap + 3x DiffuseA/B/C, no NormalA/B/C)
};

struct PomShaderSpec {
  std::string_view name;
  PomKind kind;
  std::string_view uv_expr;          // primary UV register (e.g. "r0.xy")
  std::string_view anchor_line;      // first material fetch line to insert POM right before
  std::string_view puddle_uv;        // optional PuddleSampler pre-sample UV expression (empty if none)
  std::string_view puddle_fetch_uv;  // UV expression used in shader's own PuddleSampler fetch
  std::string_view puddle_scale;     // UV scale relative to pomRes.uv ("0.5f" or "1.0f")
  std::string_view splat_reg;        // ChannelMap xyz register for terrain/grass (empty otherwise)
};

constexpr PomShaderSpec kPomShaders[] = {
    {"xCityRoad__PSCityRoad", PomKind::kRoad, "r0.xy",
     "r5.xw = tfetch2D(DiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex, r0.xy, float2(0, 0)).yx;",
     "r0.xy * c254.yy", "r4.xy", "0.5f", ""},
    {"xCityRoad__PSMultiLight", PomKind::kRoad, "r3.xy",
     "r4.zw = tfetch2D(DiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex, r3.xy, float2(0, 0)).xy;",
     "r3.xy * c253.yy", "r4.xy", "0.5f", ""},
    {"xCityTunnelRoad__PSCityTunnelRoad", PomKind::kRoad, "r1.xy",
     "r5.xw = tfetch2D(DiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex, r1.xy, float2(0, 0)).xy;",
     "r1.xy", "r1.xy", "1.0f", ""},
    {"xCityTunnelRoad__PSMultiLight", PomKind::kRoad, "r3.xy",
     "r4.zw = tfetch2D(DiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex, r3.xy, float2(0, 0)).xy;",
     "r3.xy", "r3.xy", "1.0f", ""},
    {"xCityRiverRoad__PSCityRiverRoad", PomKind::kHeightSpec, "r5.xy",
     "r11.xyzw = tfetch2D(DiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex, r5.xy, float2(0, 0)).xyzw;",
     "", "", "", ""},
    {"xCityRiverRoad__PSMultiLight", PomKind::kHeightSpec, "r5.xy",
     "r14.xyzw = tfetch2D(HeightSpecularSampler_Texture2DDescriptorIndex, HeightSpecularSampler_SamplerDescriptorIndex, r5.xy, float2(0, 0)).xyzw;",
     "", "", "", ""},
    {"xCitySidewalk__PSCitySidewalk", PomKind::kSidewalk, "r3.xy",
     "r3.xyzw = tfetch2D(DiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex, r3.xy, float2(0, 0)).zyxw;",
     "", "", "", ""},
    {"xCitySidewalk__PSMultiLight", PomKind::kSidewalk, "r3.xy",
     "r7.xyzw = tfetch2D(DiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex, r3.xy, float2(0, 0)).xwyz;",
     "", "", "", ""},
    {"xCityGroundGrime__PSCityGroundGrime", PomKind::kHeightSpec, "r5.xy",
     "r1.xyz = tfetch2D(HeightSpecularSampler_Texture2DDescriptorIndex, HeightSpecularSampler_SamplerDescriptorIndex, r5.xy, float2(0, 0)).xyw;",
     "", "", "", ""},
    {"xCityGroundGrime__PSMultiLight", PomKind::kHeightSpec, "r4.xy",
     "r15.xyz = tfetch2D(HeightSpecularSampler_Texture2DDescriptorIndex, HeightSpecularSampler_SamplerDescriptorIndex, r4.xy, float2(0, 0)).xyw;",
     "", "", "", ""},
    {"xCityGroundDecalGrime__PSCityGroundDecalGrime", PomKind::kHeightSpec, "r5.xy",
     "r4.xyzw = tfetch2D(DiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex, r5.xy, float2(0, 0)).xyzw;",
     "", "", "", ""},
    {"xCityGroundDecalGrime__PSMultiLight", PomKind::kHeightSpec, "r4.xy",
     "r8.xyzw = tfetch2D(DiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex, r4.xy, float2(0, 0)).wxyz;",
     "", "", "", ""},
    {"xCityGroundGrimeDecal__PSCityGroundGrimeDecal", PomKind::kHeightSpec, "r5.xy",
     "r8.xyz = tfetch2D(HeightSpecularSampler_Texture2DDescriptorIndex, HeightSpecularSampler_SamplerDescriptorIndex, r5.xy, float2(0, 0)).xyw;",
     "", "", "", ""},
    {"xCityGroundGrimeDecal__PSMultiLight", PomKind::kHeightSpec, "r4.xy",
     "r15.xyz = tfetch2D(HeightSpecularSampler_Texture2DDescriptorIndex, HeightSpecularSampler_SamplerDescriptorIndex, r4.xy, float2(0, 0)).xyw;",
     "", "", "", ""},
    {"xCityTerrain__PSCityTerrain", PomKind::kTerrain, "r5.xy",
     "r0.xyz = tfetch2D(ChannelMapSampler_Texture2DDescriptorIndex, ChannelMapSampler_SamplerDescriptorIndex, r5.zw, float2(0, 0)).xyz;",
     "", "", "", "r0.xyz"},
    {"xCityTerrain__PSMultiLight", PomKind::kTerrain, "r4.xy",
     "r7.xyz = tfetch2D(ChannelMapSampler_Texture2DDescriptorIndex, ChannelMapSampler_SamplerDescriptorIndex, r4.zw, float2(0, 0)).xyz;",
     "", "", "", "r7.xyz"},
    {"xCityGrass__PSCityGrass", PomKind::kGrass, "r3.xy",
     "r5.xyz = tfetch2D(ChannelMapSampler_Texture2DDescriptorIndex, ChannelMapSampler_SamplerDescriptorIndex, r3.zw, float2(0, 0)).xyz;",
     "", "", "", "r5.xyz"},
    {"xCityGrass__PSMultiLight", PomKind::kGrass, "r2.xy",
     "r4.xyz = tfetch2D(ChannelMapSampler_Texture2DDescriptorIndex, ChannelMapSampler_SamplerDescriptorIndex, r2.zw, float2(0, 0)).xyz;",
     "", "", "", "r4.xyz"},
};

const PomShaderSpec* FindSpec(std::string_view name) {
  for (const PomShaderSpec& s : kPomShaders) {
    if (s.name == name) return &s;
  }
  return nullptr;
}

constexpr std::string_view kAlphaTestAnchor = "[branch] if (g_SpecConstants() & SPEC_CONSTANT_ALPHA_TEST)";
constexpr std::string_view kGBufferNormalAnchor = "oC1 = GbRt1Encode(gbN);";

constexpr std::string_view kPomHelper = R"HLSL(// LARecomp variant pom (src/shaderpack/variants/pom.cpp):
// RealityFX-ported Parallax Occlusion Mapping for MCLA roads, sidewalks, ground, and terrain.
// Constants (176 bytes, 11 x float4):
//   g_PomInvVp0..3 : camera-relative NDC->world inverse matrix (maps [ndc,1] -> camToPos)
//   g_PomVpInv     : x=vp.x, y=vp.y, z=1/vp.width, w=1/vp.height
//   g_PomCamPos    : xyz=camera world pos, w=road_depth (0=off)
//   g_PomSunDir    : xyz=active sun/moon dir (toward light), w=shadow_strength
//   g_PomParams0   : x=road_source(0..5), y=ground_source(0..5), z=invert(0/1), w=smoothing
//   g_PomParams1   : x=max_steps, y=grazing_limit, z=fade_start, w=fade_end
//   g_PomParams2   : x=tarmac_boost, y=puddle_flatten, z=shadow_fade_end, w=debug_mode(0..6)
//   g_PomParams3   : x=ground_depth, y=reserved, z=highpass_gain, w=highpass_lod

struct PomResult
{
    float2 uv;
    float2 dx;
    float2 dy;
    float2 maxOffset;
    float  shadow;
    float  height;
    float  steps;
    float  dist;
    float  fade;
    float3 worldGrad;
    float3 camToPos;
    bool   hit;
};

float PomLum(float3 c)
{
    return dot(c, float3(0.2126f, 0.7152f, 0.0722f));
}

float PomDither(float2 fragCoord)
{
    uint2 p = uint2(fragCoord);
    return float(p.x & 1u) * 0.5f + float(p.y & 1u) * 0.25f;
}

float3 PomReconstructCamToPos(float4 iPos)
{
    float2 suv = (iPos.xy - g_PomVpInv.xy) * g_PomVpInv.zw;
    float4 ndc = float4(suv.x * 2.0f - 1.0f, 1.0f - suv.y * 2.0f, iPos.z, 1.0f);
    float4 hp = float4(
        dot(ndc, g_PomInvVp0),
        dot(ndc, g_PomInvVp1),
        dot(ndc, g_PomInvVp2),
        dot(ndc, g_PomInvVp3));
    float invW = rcp(abs(hp.w) > 1e-6f ? hp.w : 1e-6f);
    return hp.xyz * invW;
}

// Evaluates height [0..1] for single-layer materials (roads, sidewalks, river road, ground grime/decals).
// Uses perceptual luminance sqrt(lum) on PWL-linearized diffuse taps so dark asphalt retains full [0..1] contrast
// on MCLA's low-res DXT textures and Hybrid mode 5 isolates black tarmac repairs cleanly.
// mode: 0=DiffLum, 1=InvDiffLum, 2=HighPass, 3=InvHighPass, 4=Spec/HeightMap, 5=Hybrid Raised Tarmac.
float PomEvalHeight(float4 diffTap, float4 auxTap, bool isRoad2Ch, bool hasAux, float lumLow, int mode)
{
    float linLum = isRoad2Ch ? diffTap.x : PomLum(diffTap.rgb);
    float lum = sqrt(max(linLum, 0.0f));
    float h = 0.5f;
    if (mode == 0) h = lum;
    else if (mode == 1) h = 1.0f - lum;
    else if (mode == 2) h = 0.5f + (lum - lumLow) * g_PomParams3.z;
    else if (mode == 3) h = 0.5f - (lum - lumLow) * g_PomParams3.z;
    else if (mode == 4)
    {
        h = hasAux ? auxTap.x : (isRoad2Ch ? diffTap.y : diffTap.w);
    }
    else
    {
        // Mode 5: Hybrid Asphalt + Raised Black Tarmac Repairs.
        float baseH = 0.45f + (lum - lumLow) * g_PomParams3.z * 0.75f;
        float tarMask = smoothstep(0.28f, 0.14f, lum);
        h = baseH + tarMask * g_PomParams2.x;
    }
    h = saturate(h);
    if (g_PomParams0.z > 0.5f) h = 1.0f - h;
    return h;
}

PomResult PomMarchSingle(
    uint diffTex, uint diffSamp,
    uint auxTex, uint auxSamp,
    bool isRoad2Ch, bool hasAux, bool isGround,
    float2 uv, float4 iPos, float puddleMask)
{
    PomResult r;
    r.uv = uv;
    r.dx = ddx(uv);
    r.dy = ddy(uv);
    r.maxOffset = float2(0.0f, 0.0f);
    r.shadow = 1.0f;
    r.height = 0.5f;
    r.steps = 0.0f;
    r.fade = 0.0f;
    r.worldGrad = float3(0.0f, 0.0f, 0.0f);
    r.hit = false;

    // Uniform-control-flow derivatives up front.
    r.camToPos = PomReconstructCamToPos(iPos);
    float3 dp1 = ddx(r.camToPos);
    float3 dp2 = ddy(r.camToPos);
    float baseLod = getCompTexLod2D(diffTex, diffSamp, uv).x + g_PomParams0.w;
    r.dist = length(r.camToPos);

    float depth = isGround ? g_PomParams3.x : g_PomCamPos.w;
    float fadeStart = g_PomParams1.z;
    float fadeEnd = g_PomParams1.w;
    int debugMode = int(g_PomParams2.w + 0.5f);

    // Debug mode 6: Split-Screen A/B (left half = POM ON, right half = POM OFF).
    if (debugMode == 6 && ((iPos.x - g_PomVpInv.x) * g_PomVpInv.z) > 0.5f)
        return r;

    if (depth <= 1e-5f || fadeEnd <= 0.5f || r.dist >= fadeEnd || r.dist <= 1e-3f)
        return r;

    // Smooth S-curve distance fade so relief, normals, cavity, and shadows all vanish seamlessly.
    float distFade = 1.0f - smoothstep(fadeStart, max(fadeEnd, fadeStart + 0.01f), r.dist);
    distFade = distFade * distFade * (3.0f - 2.0f * distFade);
    float wetDamp = 1.0f - saturate(puddleMask) * g_PomParams2.y;
    r.fade = distFade * wetDamp;
    float effDepth = depth * r.fade;
    if (effDepth <= 1e-5f)
        return r;

    // Geometric normal from camera-relative world position derivatives.
    float3 crossP = cross(dp1, dp2);
    float cLenSq = dot(crossP, crossP);
    if (cLenSq <= 1e-20f)
        return r;
    float cLen = sqrt(cLenSq);
    float3 N = crossP / cLen;
    float3 V = -r.camToPos / r.dist;
    if (dot(V, N) < 0.0f) N = -N;

    // Exact metric surface gradients gradU, gradV (in UV per metre) so parallax follows the true 3D
    // camera ray regardless of anisotropic/stretched road UVs or camera orientation.
    float det = dot(N, crossP);
    float invDetSigned = ((det < 0.0f) ? -1.0f : 1.0f) / max(abs(det), 1e-12f);
    float3 dp2perp = cross(dp2, N) * invDetSigned;
    float3 dp1perp = cross(N, dp1) * invDetSigned;
    float3 gradU = dp2perp * r.dx.x + dp1perp * r.dy.x;
    float3 gradV = dp2perp * r.dx.y + dp1perp * r.dy.y;
    if (dot(gradU, gradU) <= 1e-20f && dot(gradV, gradV) <= 1e-20f)
        return r;

    float VdotN = max(dot(V, N), 0.0f);
    float3 V_tan = V - N * VdotN;
    float maxSteps = clamp(g_PomParams1.x, 4.0f, 32.0f);
    float grazing = max(g_PomParams1.y, 0.05f);
    float angleScale = saturate(1.0f - VdotN);
    float numSteps = lerp(6.0f, maxSteps, angleScale * distFade);
    r.steps = numSteps;
    float stepSize = 1.0f / numSteps;

    int mode = int((isGround ? g_PomParams0.y : g_PomParams0.x) + 0.5f);
    float mip = max(0.0f, baseLod);
    float lumLow = 0.5f;
    if (mode == 2 || mode == 3 || mode == 5)
    {
        float4 lowTap = tfetch2DLod(diffTex, diffSamp, uv, float2(0.0f, 0.0f), g_PomParams3.w);
        lumLow = sqrt(max(isRoad2Ch ? lowTap.x : PomLum(lowTap.rgb), 0.0f));
    }

    // World-space ray displacement in metres, projected onto metric gradU/gradV.
    float3 deltaP = -V_tan * (effDepth / max(VdotN, grazing));
    float2 maxOffset = float2(dot(deltaP, gradU), dot(deltaP, gradV));
    float offLen = length(maxOffset);
    if (offLen > 0.15f) maxOffset *= (0.15f / offLen);
    r.maxOffset = maxOffset;
    float2 stepUV = maxOffset * stepSize;

    float dither = PomDither(iPos.xy);
    float2 currUV = (uv - maxOffset * 0.5f) + stepUV * dither;
    float currRayH = 1.0f - stepSize * dither;

    float4 dTap = tfetch2DLod(diffTex, diffSamp, currUV, float2(0.0f, 0.0f), mip);
    float4 aTap = (hasAux && mode == 4) ? tfetch2DLod(auxTex, auxSamp, currUV, float2(0.0f, 0.0f), mip) : float4(0.0f, 0.0f, 0.0f, 0.0f);
    float currH = PomEvalHeight(dTap, aTap, isRoad2Ch, hasAux, lumLow, mode);

    int hitStep = 0;
    [loop]
    for (int i = 0; i < 32; ++i)
    {
        if (float(i) >= numSteps || currH >= currRayH)
            break;
        hitStep = i + 1;
        currRayH -= stepSize;
        currUV += stepUV;
        dTap = tfetch2DLod(diffTex, diffSamp, currUV, float2(0.0f, 0.0f), mip);
        aTap = (hasAux && mode == 4) ? tfetch2DLod(auxTex, auxSamp, currUV, float2(0.0f, 0.0f), mip) : float4(0.0f, 0.0f, 0.0f, 0.0f);
        currH = PomEvalHeight(dTap, aTap, isRoad2Ch, hasAux, lumLow, mode);
    }

    // 4-step binary search refinement (guarded against stepping above top plane on step 0).
    float2 pt0 = (hitStep > 0) ? (currUV - stepUV) : currUV;
    float2 pt1 = currUV;
    float h0 = min(currRayH + stepSize, 1.0f);
    float h1 = max(currRayH, 0.0f);
    [unroll]
    for (int j = 0; j < 4; ++j)
    {
        float2 midUV = (pt0 + pt1) * 0.5f;
        float midRayH = (h0 + h1) * 0.5f;
        dTap = tfetch2DLod(diffTex, diffSamp, midUV, float2(0.0f, 0.0f), mip);
        aTap = (hasAux && mode == 4) ? tfetch2DLod(auxTex, auxSamp, midUV, float2(0.0f, 0.0f), mip) : float4(0.0f, 0.0f, 0.0f, 0.0f);
        float hMid = PomEvalHeight(dTap, aTap, isRoad2Ch, hasAux, lumLow, mode);
        float hit = (hMid >= midRayH) ? 1.0f : 0.0f;
        pt1 = lerp(pt1, midUV, hit);
        h1 = lerp(h1, midRayH, hit);
        pt0 = lerp(midUV, pt0, hit);
        h0 = lerp(midRayH, h0, hit);
    }

    r.uv = pt1;
    r.height = saturate(h1);
    r.hit = true;

    // World-space locked centered metric height gradient (camera-rotation invariant, smooth on low-res DXT).
    if (r.fade > 0.02f)
    {
        float uvArea = abs(r.dx.x * r.dy.y - r.dx.y * r.dy.x);
        float eps = clamp(sqrt(max(uvArea, 1e-10f)) * 1.5f, 0.0025f, 0.015f);
        float gMip = mip + 0.5f;
        float4 dUp = tfetch2DLod(diffTex, diffSamp, r.uv + float2(eps, 0.0f), float2(0.0f, 0.0f), gMip);
        float4 aUp = (hasAux && mode == 4) ? tfetch2DLod(auxTex, auxSamp, r.uv + float2(eps, 0.0f), float2(0.0f, 0.0f), gMip) : float4(0.0f, 0.0f, 0.0f, 0.0f);
        float hUp = PomEvalHeight(dUp, aUp, isRoad2Ch, hasAux, lumLow, mode);
        float4 dUm = tfetch2DLod(diffTex, diffSamp, r.uv - float2(eps, 0.0f), float2(0.0f, 0.0f), gMip);
        float4 aUm = (hasAux && mode == 4) ? tfetch2DLod(auxTex, auxSamp, r.uv - float2(eps, 0.0f), float2(0.0f, 0.0f), gMip) : float4(0.0f, 0.0f, 0.0f, 0.0f);
        float hUm = PomEvalHeight(dUm, aUm, isRoad2Ch, hasAux, lumLow, mode);
        float4 dVp = tfetch2DLod(diffTex, diffSamp, r.uv + float2(0.0f, eps), float2(0.0f, 0.0f), gMip);
        float4 aVp = (hasAux && mode == 4) ? tfetch2DLod(auxTex, auxSamp, r.uv + float2(0.0f, eps), float2(0.0f, 0.0f), gMip) : float4(0.0f, 0.0f, 0.0f, 0.0f);
        float hVp = PomEvalHeight(dVp, aVp, isRoad2Ch, hasAux, lumLow, mode);
        float4 dVm = tfetch2DLod(diffTex, diffSamp, r.uv - float2(0.0f, eps), float2(0.0f, 0.0f), gMip);
        float4 aVm = (hasAux && mode == 4) ? tfetch2DLod(auxTex, auxSamp, r.uv - float2(0.0f, eps), float2(0.0f, 0.0f), gMip) : float4(0.0f, 0.0f, 0.0f, 0.0f);
        float hVm = PomEvalHeight(dVm, aVm, isRoad2Ch, hasAux, lumLow, mode);
        float dhDu = (hUp - hUm) / (2.0f * eps);
        float dhDv = (hVp - hVm) / (2.0f * eps);
        float3 gW = (dhDu * gradU + dhDv * gradV) * effDepth;
        float gLen = length(gW);
        if (gLen > 2.0f) gW *= (2.0f / gLen);
        // Smooth glassy meniscus strictly inside existing standing puddles while keeping full 3D
        // bumpy normals on wet non-puddle asphalt and raised bumps poking out of puddles.
        float standingWater = saturate((puddleMask - 0.35f) * 2.5f) * smoothstep(0.05f, 0.25f, puddleMask);
        r.worldGrad = gW * (1.0f - standingWater * 0.80f);
    }

    // 6-step directional self-shadowing against MCLA's live sun (day) or moon (night).
    float shadowStr = g_PomSunDir.w;
    float shadowEnd = max(g_PomParams2.z, 1.0f);
    float shadowFade = (1.0f - smoothstep(shadowEnd * 0.25f, shadowEnd, r.dist)) * r.fade;
    if (shadowStr > 0.001f && shadowFade > 0.001f && r.height < 0.99f)
    {
        float3 sunDir = g_PomSunDir.xyz;
        float ll = dot(sunDir, sunDir);
        if (ll > 1e-8f)
        {
            float3 L = sunDir * rsqrt(ll);
            float LdotN = dot(L, N);
            float facing = smoothstep(0.0f, 0.15f, LdotN);
            float sh = 1.0f;
            if (facing > 0.0f)
            {
                float remH = max(1.0f - r.height, 0.05f);
                float invN = 1.0f / 6.0f;
                float sStepH = remH * invN;
                float3 L_tan = L - N * LdotN;
                float3 deltaPs = L_tan * (effDepth * 1.4f * remH / max(LdotN, 0.14f));
                float2 sStepUV = float2(dot(deltaPs, gradU), dot(deltaPs, gradV)) * invN;
                // Ensure shadow steps cross at least ~0.6 texel on MCLA's low-res 256/512 textures.
                float sLen = length(sStepUV);
                float minStep = 0.0022f * r.fade;
                if (sLen > 1e-6f && sLen < minStep) sStepUV *= (minStep / sLen);
                float startBias = 0.25f + dither * 0.75f;
                float rayH = r.height + sStepH * startBias;
                float2 sUV = r.uv + sStepUV * startBias;

                [unroll]
                for (int s = 0; s < 6; ++s)
                {
                    dTap = tfetch2DLod(diffTex, diffSamp, sUV, float2(0.0f, 0.0f), mip);
                    aTap = (hasAux && mode == 4) ? tfetch2DLod(auxTex, auxSamp, sUV, float2(0.0f, 0.0f), mip) : float4(0.0f, 0.0f, 0.0f, 0.0f);
                    float hS = PomEvalHeight(dTap, aTap, isRoad2Ch, hasAux, lumLow, mode);
                    float pen = max(hS - rayH, 0.0f) * (1.0f - (float(s) + 0.5f) * invN);
                    sh = min(sh, saturate(1.0f - pen * 8.0f));
                    rayH += sStepH;
                    sUV += sStepUV;
                }
            }
            float rawShadow = lerp(1.0f, sh, facing);
            r.shadow = lerp(1.0f, rawShadow, shadowFade * shadowStr);
        }
    }
    return r;
}

// 3-layer splat-weighted POM for xCityTerrain & xCityGrass (uses unified ground depth & source).
float PomSampleTerrainHeight(
    uint diffA, uint sampA, uint diffB, uint sampB, uint diffC, uint sampC,
    float2 uv, float mip, float3 splatW, float lumLow, int mode)
{
    float linLum = 0.0f;
    if (splatW.x > 0.01f) linLum += PomLum(tfetch2DLod(diffA, sampA, uv, float2(0.0f, 0.0f), mip).rgb) * splatW.x;
    if (splatW.y > 0.01f) linLum += PomLum(tfetch2DLod(diffB, sampB, uv, float2(0.0f, 0.0f), mip).rgb) * splatW.y;
    if (splatW.z > 0.01f) linLum += PomLum(tfetch2DLod(diffC, sampC, uv, float2(0.0f, 0.0f), mip).rgb) * splatW.z;
    float lum = sqrt(max(linLum, 0.0f));
    float h = 0.5f;
    if (mode == 0) h = lum;
    else if (mode == 1) h = 1.0f - lum;
    else if (mode == 2) h = 0.5f + (lum - lumLow) * g_PomParams3.z;
    else if (mode == 3) h = 0.5f - (lum - lumLow) * g_PomParams3.z;
    else
    {
        float baseH = 0.45f + (lum - lumLow) * g_PomParams3.z * 0.75f;
        float darkMask = smoothstep(0.28f, 0.14f, lum);
        h = baseH + darkMask * g_PomParams2.x;
    }
    h = saturate(h);
    if (g_PomParams0.z > 0.5f) h = 1.0f - h;
    return h;
}

PomResult PomMarchTerrain(
    uint diffA, uint sampA, uint diffB, uint sampB, uint diffC, uint sampC,
    float3 splatRaw, float2 uv, float4 iPos)
{
    PomResult r;
    r.uv = uv;
    r.dx = ddx(uv);
    r.dy = ddy(uv);
    r.maxOffset = float2(0.0f, 0.0f);
    r.shadow = 1.0f;
    r.height = 0.5f;
    r.steps = 0.0f;
    r.fade = 0.0f;
    r.worldGrad = float3(0.0f, 0.0f, 0.0f);
    r.hit = false;

    r.camToPos = PomReconstructCamToPos(iPos);
    float3 dp1 = ddx(r.camToPos);
    float3 dp2 = ddy(r.camToPos);
    float baseLod = getCompTexLod2D(diffA, sampA, uv).x + g_PomParams0.w;
    r.dist = length(r.camToPos);

    float depth = g_PomParams3.x;
    float fadeStart = g_PomParams1.z;
    float fadeEnd = g_PomParams1.w;
    int debugMode = int(g_PomParams2.w + 0.5f);
    if (debugMode == 6 && ((iPos.x - g_PomVpInv.x) * g_PomVpInv.z) > 0.5f)
        return r;
    if (depth <= 1e-5f || fadeEnd <= 0.5f || r.dist >= fadeEnd || r.dist <= 1e-3f)
        return r;

    float fade = 1.0f - smoothstep(fadeStart, max(fadeEnd, fadeStart + 0.01f), r.dist);
    fade = fade * fade * (3.0f - 2.0f * fade);
    r.fade = fade;
    float effDepth = depth * fade;
    if (effDepth <= 1e-5f)
        return r;

    float3 crossP = cross(dp1, dp2);
    float cLenSq = dot(crossP, crossP);
    if (cLenSq <= 1e-20f)
        return r;
    float cLen = sqrt(cLenSq);
    float3 N = crossP / cLen;
    float3 V = -r.camToPos / r.dist;
    if (dot(V, N) < 0.0f) N = -N;

    float det = dot(N, crossP);
    float invDetSigned = ((det < 0.0f) ? -1.0f : 1.0f) / max(abs(det), 1e-12f);
    float3 dp2perp = cross(dp2, N) * invDetSigned;
    float3 dp1perp = cross(N, dp1) * invDetSigned;
    float3 gradU = dp2perp * r.dx.x + dp1perp * r.dy.x;
    float3 gradV = dp2perp * r.dx.y + dp1perp * r.dy.y;
    if (dot(gradU, gradU) <= 1e-20f && dot(gradV, gradV) <= 1e-20f)
        return r;

    float3 splatW = max(splatRaw, 0.0f);
    float wSum = splatW.x + splatW.y + splatW.z;
    splatW = (wSum > 1e-4f) ? (splatW / wSum) : float3(1.0f, 0.0f, 0.0f);

    float VdotN = max(dot(V, N), 0.0f);
    float3 V_tan = V - N * VdotN;
    float maxSteps = clamp(g_PomParams1.x, 4.0f, 32.0f);
    float grazing = max(g_PomParams1.y, 0.05f);
    float angleScale = saturate(1.0f - VdotN);
    float numSteps = lerp(6.0f, maxSteps, angleScale * fade);
    r.steps = numSteps;
    float stepSize = 1.0f / numSteps;

    int mode = int(g_PomParams0.y + 0.5f);
    float mip = max(0.0f, baseLod);
    float lumLow = 0.5f;
    if (mode == 2 || mode == 3 || mode == 5)
    {
        float linLow = 0.0f;
        if (splatW.x > 0.01f) linLow += PomLum(tfetch2DLod(diffA, sampA, uv, float2(0.0f, 0.0f), g_PomParams3.w).rgb) * splatW.x;
        if (splatW.y > 0.01f) linLow += PomLum(tfetch2DLod(diffB, sampB, uv, float2(0.0f, 0.0f), g_PomParams3.w).rgb) * splatW.y;
        if (splatW.z > 0.01f) linLow += PomLum(tfetch2DLod(diffC, sampC, uv, float2(0.0f, 0.0f), g_PomParams3.w).rgb) * splatW.z;
        lumLow = sqrt(max(linLow, 0.0f));
    }

    float3 deltaP = -V_tan * (effDepth / max(VdotN, grazing));
    float2 maxOffset = float2(dot(deltaP, gradU), dot(deltaP, gradV));
    float offLen = length(maxOffset);
    if (offLen > 0.15f) maxOffset *= (0.15f / offLen);
    r.maxOffset = maxOffset;
    float2 stepUV = maxOffset * stepSize;
    float dither = PomDither(iPos.xy);
    float2 currUV = (uv - maxOffset * 0.5f) + stepUV * dither;
    float currRayH = 1.0f - stepSize * dither;
    float currH = PomSampleTerrainHeight(diffA, sampA, diffB, sampB, diffC, sampC, currUV, mip, splatW, lumLow, mode);

    int hitStep = 0;
    [loop]
    for (int i = 0; i < 32; ++i)
    {
        if (float(i) >= numSteps || currH >= currRayH)
            break;
        hitStep = i + 1;
        currRayH -= stepSize;
        currUV += stepUV;
        currH = PomSampleTerrainHeight(diffA, sampA, diffB, sampB, diffC, sampC, currUV, mip, splatW, lumLow, mode);
    }

    float2 pt0 = (hitStep > 0) ? (currUV - stepUV) : currUV;
    float2 pt1 = currUV;
    float h0 = min(currRayH + stepSize, 1.0f);
    float h1 = max(currRayH, 0.0f);
    [unroll]
    for (int j = 0; j < 4; ++j)
    {
        float2 midUV = (pt0 + pt1) * 0.5f;
        float midRayH = (h0 + h1) * 0.5f;
        float hMid = PomSampleTerrainHeight(diffA, sampA, diffB, sampB, diffC, sampC, midUV, mip, splatW, lumLow, mode);
        float hit = (hMid >= midRayH) ? 1.0f : 0.0f;
        pt1 = lerp(pt1, midUV, hit);
        h1 = lerp(h1, midRayH, hit);
        pt0 = lerp(midUV, pt0, hit);
        h0 = lerp(midRayH, h0, hit);
    }

    r.uv = pt1;
    r.height = saturate(h1);
    r.hit = true;

    // World-space locked centered metric height gradient (camera-rotation invariant, smooth on low-res DXT).
    if (r.fade > 0.02f)
    {
        float uvArea = abs(r.dx.x * r.dy.y - r.dx.y * r.dy.x);
        float eps = clamp(sqrt(max(uvArea, 1e-10f)) * 1.5f, 0.0025f, 0.015f);
        float gMip = mip + 0.5f;
        float hUp = PomSampleTerrainHeight(diffA, sampA, diffB, sampB, diffC, sampC, r.uv + float2(eps, 0.0f), gMip, splatW, lumLow, mode);
        float hUm = PomSampleTerrainHeight(diffA, sampA, diffB, sampB, diffC, sampC, r.uv - float2(eps, 0.0f), gMip, splatW, lumLow, mode);
        float hVp = PomSampleTerrainHeight(diffA, sampA, diffB, sampB, diffC, sampC, r.uv + float2(0.0f, eps), gMip, splatW, lumLow, mode);
        float hVm = PomSampleTerrainHeight(diffA, sampA, diffB, sampB, diffC, sampC, r.uv - float2(0.0f, eps), gMip, splatW, lumLow, mode);
        float dhDu = (hUp - hUm) / (2.0f * eps);
        float dhDv = (hVp - hVm) / (2.0f * eps);
        float3 gW = (dhDu * gradU + dhDv * gradV) * effDepth;
        float gLen = length(gW);
        if (gLen > 2.0f) gW *= (2.0f / gLen);
        r.worldGrad = gW;
    }

    float shadowStr = g_PomSunDir.w;
    float shadowEnd = max(g_PomParams2.z, 1.0f);
    float shadowFade = (1.0f - smoothstep(shadowEnd * 0.25f, shadowEnd, r.dist)) * r.fade;
    if (shadowStr > 0.001f && shadowFade > 0.001f && r.height < 0.99f)
    {
        float3 sunDir = g_PomSunDir.xyz;
        float ll = dot(sunDir, sunDir);
        if (ll > 1e-8f)
        {
            float3 L = sunDir * rsqrt(ll);
            float LdotN = dot(L, N);
            float facing = smoothstep(0.0f, 0.15f, LdotN);
            float sh = 1.0f;
            if (facing > 0.0f)
            {
                float remH = max(1.0f - r.height, 0.05f);
                float invN = 1.0f / 6.0f;
                float sStepH = remH * invN;
                float3 L_tan = L - N * LdotN;
                float3 deltaPs = L_tan * (effDepth * 1.4f * remH / max(LdotN, 0.14f));
                float2 sStepUV = float2(dot(deltaPs, gradU), dot(deltaPs, gradV)) * invN;
                float sLen = length(sStepUV);
                float minStep = 0.0022f * r.fade;
                if (sLen > 1e-6f && sLen < minStep) sStepUV *= (minStep / sLen);
                float startBias = 0.25f + dither * 0.75f;
                float rayH = r.height + sStepH * startBias;
                float2 sUV = r.uv + sStepUV * startBias;
                [unroll]
                for (int s = 0; s < 6; ++s)
                {
                    float hS = PomSampleTerrainHeight(diffA, sampA, diffB, sampB, diffC, sampC, sUV, mip, splatW, lumLow, mode);
                    float pen = max(hS - rayH, 0.0f) * (1.0f - (float(s) + 0.5f) * invN);
                    sh = min(sh, saturate(1.0f - pen * 8.0f));
                    rayH += sStepH;
                    sUV += sStepUV;
                }
            }
            float rawShadow = lerp(1.0f, sh, facing);
            r.shadow = lerp(1.0f, rawShadow, shadowFade * shadowStr);
        }
    }
    return r;
}

// Modulates MCLA's existing 2D PuddleSampler.z strictly where puddles already exist (edgeMask == 0
// when puddleZ == 0), so puddle borders wrap naturally around 3D asphalt relief and raised bumps poke
// out of puddles WITHOUT adding artificial mirror gloss to dry or non-puddle road areas.
float PomModulatePuddle(float puddleZ, PomResult p, float wetness)
{
    if (!p.hit || p.fade <= 1e-5f || wetness <= 1e-4f) return puddleZ;
    float edgeMask = smoothstep(0.02f, 0.25f, puddleZ);
    float heightDelta = (0.5f - p.height) * 0.35f * edgeMask * p.fade * saturate(wetness);
    return saturate(puddleZ + heightDelta);
}

// Perturbs G-buffer world normal from world-space heightfield gradient (camera-independent, dither-free)
// so deferred street lamps, car headlights, RTAO, GI bounce, and SSR react to 3D POM relief day and night.
float3 PomPerturbNormal(float3 worldN, PomResult p)
{
    if (!p.hit || p.fade <= 1e-5f) return worldN;
    float3 b = worldN - p.worldGrad * (0.45f * p.fade);
    float len = length(b);
    if (isnan(len) || isinf(len) || len < 1e-12f) return worldN;
    return b / len;
}

// Applies directional POM self-shadowing + smooth-faded micro-cavity depth + optional F4 debug visualizers.
float3 PomFinalizeColor(float3 color, PomResult p, float2 origUv, float4 iPos)
{
    int debugMode = int(g_PomParams2.w + 0.5f);
    if (p.hit && p.fade > 1e-5f)
    {
        float cavity = lerp(1.0f, 0.78f + 0.22f * p.height, g_PomSunDir.w * 0.45f * p.fade);
        color *= p.shadow * cavity;
    }
    if (debugMode <= 0) return color;
    const float dbgScale = 0.25f;
    if (debugMode == 1) return lerp(0.5f, p.height, p.fade).xxx * dbgScale;
    if (debugMode == 2)
    {
        float maxLen = max(length(p.maxOffset), 1e-6f);
        float mag = p.hit ? saturate(length(p.uv - origUv) / maxLen) : 0.0f;
        return float3(saturate((mag - 0.95f) * 20.0f), mag, 0.0f) * dbgScale;
    }
    if (debugMode == 3) return saturate(p.steps / max(g_PomParams1.x, 1.0f)).xxx * dbgScale;
    if (debugMode == 4) return saturate(p.fade).xxx * dbgScale;
    if (debugMode == 5) return p.shadow.xxx * dbgScale;
    if (debugMode == 6)
    {
        float sx = (iPos.x - g_PomVpInv.x) * g_PomVpInv.z;
        if (abs(sx - 0.5f) < 0.0012f) return float3(1.0f, 0.85f, 0.1f) * dbgScale;
    }
    return color;
}
)HLSL";

// Replaces `tfetch2D(<sampler>, <uv>, float2(0, 0))` with `tfetch2DGrad(<sampler>, pomRes.uv, float2(0, 0), pomRes.dx, pomRes.dy)`.
bool RewriteFetchToGrad(std::string& text, std::string_view sampler_prefix, std::string_view uv_expr) {
  const std::string target = "tfetch2D(" + std::string(sampler_prefix) + "_Texture2DDescriptorIndex, " +
                             std::string(sampler_prefix) + "_SamplerDescriptorIndex, " +
                             std::string(uv_expr) + ", float2(0, 0))";
  const std::string repl = "tfetch2DGrad(" + std::string(sampler_prefix) + "_Texture2DDescriptorIndex, " +
                           std::string(sampler_prefix) + "_SamplerDescriptorIndex, pomRes.uv, float2(0, 0), pomRes.dx, pomRes.dy)";
  const size_t pos = text.find(target);
  if (pos == std::string::npos) return false;
  text.replace(pos, target.size(), repl);
  return true;
}

}  // namespace

bool IsPomShader(std::string_view name) { return FindSpec(name) != nullptr; }

VariantTransformResult TransformPomHlsl(const VariantShader& shader, std::string_view hlsl,
                                        const StageContext& ctx) {
  VariantTransformResult result;
  const auto fail = [&](std::string message) {
    result.ok = false;
    result.skip = false;
    result.hlsl.clear();
    result.error = std::move(message);
    return result;
  };

  const PomShaderSpec* spec = FindSpec(shader.name);
  if (!spec) {
    result.skip = true;
    return result;
  }

  std::string text = NormalizeNewlines(hlsl);

  static constexpr ConstantMember kMembers[] = {
      {"float4", "g_PomInvVp0"},
      {"float4", "g_PomInvVp1"},
      {"float4", "g_PomInvVp2"},
      {"float4", "g_PomInvVp3"},
      {"float4", "g_PomVpInv"},
      {"float4", "g_PomCamPos"},
      {"float4", "g_PomSunDir"},
      {"float4", "g_PomParams0"},
      {"float4", "g_PomParams1"},
      {"float4", "g_PomParams2"},
      {"float4", "g_PomParams3"},
  };
  std::string const_err;
  if (!DeclareConstants(text, ctx, "pom (src/shaderpack/variants/pom.cpp)", kMembers, &const_err)) {
    return fail("pom: " + const_err);
  }

  // Insert helper library right before `#ifndef __spirv__\n[shader("pixel")]` so both DXIL and SPIR-V see it.
  size_t helper_pos = text.find("#ifndef __spirv__\n[shader(\"pixel\")]");
  if (helper_pos == std::string::npos) {
    helper_pos = text.find("[shader(\"pixel\")]");
  }
  if (helper_pos == std::string::npos) {
    helper_pos = text.find("void main(");
  }
  if (helper_pos == std::string::npos) {
    return fail("pom: missing void main(");
  }
  text.insert(helper_pos, std::string(kPomHelper) + "\n");

  // Build per-shader POM invocation right before the first material fetch.
  std::string pom_call;
  pom_call += "\t// pom (pom.cpp): Parallax Occlusion Mapping\n";
  pom_call += "\tfloat2 pomOrigUv = " + std::string(spec->uv_expr) + ";\n";
  if (spec->kind == PomKind::kRoad) {
    if (!spec->puddle_uv.empty()) {
      pom_call += "\tfloat pomPuddle = tfetch2DLod(PuddleSampler_Texture2DDescriptorIndex, PuddleSampler_SamplerDescriptorIndex, " +
                  std::string(spec->puddle_uv) + ", float2(0.0f, 0.0f), 0.0f).z * saturate(gReflectionParams.x);\n";
    } else {
      pom_call += "\tfloat pomPuddle = 0.0f;\n";
    }
    pom_call += "\tPomResult pomRes = PomMarchSingle(\n"
                "\t\tDiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex,\n"
                "\t\t0u, 0u, true, false, false, pomOrigUv, iPos, pomPuddle);\n";
  } else if (spec->kind == PomKind::kHeightSpec) {
    const bool is_ground = !spec->name.starts_with("xCityRiverRoad");
    pom_call += "\tPomResult pomRes = PomMarchSingle(\n"
                "\t\tDiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex,\n"
                "\t\tHeightSpecularSampler_Texture2DDescriptorIndex, HeightSpecularSampler_SamplerDescriptorIndex,\n"
                "\t\tfalse, true, " + std::string(is_ground ? "true" : "false") + ", pomOrigUv, iPos, 0.0f);\n";
  } else if (spec->kind == PomKind::kSidewalk) {
    pom_call += "\tPomResult pomRes = PomMarchSingle(\n"
                "\t\tDiffuseSampler_Texture2DDescriptorIndex, DiffuseSampler_SamplerDescriptorIndex,\n"
                "\t\t0u, 0u, false, false, true, pomOrigUv, iPos, 0.0f);\n";
  } else {
    pom_call += "\tPomResult pomRes = PomMarchTerrain(\n"
                "\t\tDiffuseSamplerA_Texture2DDescriptorIndex, DiffuseSamplerA_SamplerDescriptorIndex,\n"
                "\t\tDiffuseSamplerB_Texture2DDescriptorIndex, DiffuseSamplerB_SamplerDescriptorIndex,\n"
                "\t\tDiffuseSamplerC_Texture2DDescriptorIndex, DiffuseSamplerC_SamplerDescriptorIndex,\n"
                "\t\t" + std::string(spec->splat_reg) + ", pomOrigUv, iPos);\n";
  }

  const size_t anchor_pos = text.find(spec->anchor_line);
  if (anchor_pos == std::string::npos) {
    return fail("pom: anchor not found in " + std::string(spec->name));
  }
  // For terrain/grass, insert right AFTER the top-level ChannelMapSampler fetch (so splat_reg is populated
  // and pomRes is in top-level function scope, outside per-layer `if (p0)` blocks).
  if (spec->kind == PomKind::kTerrain || spec->kind == PomKind::kGrass) {
    const size_t after_line = anchor_pos + spec->anchor_line.size();
    text.insert(after_line, "\n" + pom_call);
  } else {
    text.insert(anchor_pos, pom_call);
  }

  // Rewrite material fetches to use displaced `pomRes.uv` with original `pomRes.dx / pomRes.dy`.
  if (spec->kind == PomKind::kRoad) {
    if (!RewriteFetchToGrad(text, "DiffuseSampler", spec->uv_expr)) {
      return fail("pom: DiffuseSampler rewrite failed in " + std::string(spec->name));
    }
    if (!spec->puddle_fetch_uv.empty()) {
      const std::string ptarget =
          "tfetch2D(PuddleSampler_Texture2DDescriptorIndex, PuddleSampler_SamplerDescriptorIndex, " +
          std::string(spec->puddle_fetch_uv) + ", float2(0, 0)).z";
      const std::string puv = (spec->puddle_scale == "1.0f")
                                  ? "pomRes.uv"
                                  : ("pomRes.uv * " + std::string(spec->puddle_scale));
      const std::string pdx = (spec->puddle_scale == "1.0f")
                                  ? "pomRes.dx"
                                  : ("pomRes.dx * " + std::string(spec->puddle_scale));
      const std::string pdy = (spec->puddle_scale == "1.0f")
                                  ? "pomRes.dy"
                                  : ("pomRes.dy * " + std::string(spec->puddle_scale));
      const std::string prepl =
          "PomModulatePuddle(tfetch2DGrad(PuddleSampler_Texture2DDescriptorIndex, "
          "PuddleSampler_SamplerDescriptorIndex, " +
          puv + ", float2(0, 0), " + pdx + ", " + pdy + ").z, pomRes, gReflectionParams.x)";
      const size_t ppos = text.find(ptarget);
      if (ppos == std::string::npos) {
        return fail("pom: PuddleSampler rewrite failed in " + std::string(spec->name));
      }
      text.replace(ppos, ptarget.size(), prepl);
    }
  } else if (spec->kind == PomKind::kSidewalk) {
    if (!RewriteFetchToGrad(text, "DiffuseSampler", spec->uv_expr)) {
      return fail("pom: DiffuseSampler rewrite failed in " + std::string(spec->name));
    }
  } else if (spec->kind == PomKind::kHeightSpec) {
    if (!RewriteFetchToGrad(text, "DiffuseSampler", spec->uv_expr) ||
        !RewriteFetchToGrad(text, "HeightSpecularSampler", spec->uv_expr)) {
      return fail("pom: Diffuse/HeightSpecular rewrite failed in " + std::string(spec->name));
    }
  } else if (spec->kind == PomKind::kTerrain) {
    const bool ok = RewriteFetchToGrad(text, "NormalSamplerA", spec->uv_expr) &&
                    RewriteFetchToGrad(text, "DiffuseSamplerA", spec->uv_expr) &&
                    RewriteFetchToGrad(text, "NormalSamplerB", spec->uv_expr) &&
                    RewriteFetchToGrad(text, "DiffuseSamplerB", spec->uv_expr) &&
                    RewriteFetchToGrad(text, "NormalSamplerC", spec->uv_expr) &&
                    RewriteFetchToGrad(text, "DiffuseSamplerC", spec->uv_expr);
    if (!ok) {
      return fail("pom: terrain 3-layer sampler rewrite failed in " + std::string(spec->name));
    }
  } else {
    const bool ok = RewriteFetchToGrad(text, "DiffuseSamplerA", spec->uv_expr) &&
                    RewriteFetchToGrad(text, "DiffuseSamplerB", spec->uv_expr) &&
                    RewriteFetchToGrad(text, "DiffuseSamplerC", spec->uv_expr);
    if (!ok) {
      return fail("pom: grass 3-layer sampler rewrite failed in " + std::string(spec->name));
    }
  }

  // Forward POM-perturbed normal into G-buffer RT1 when kFeatureGBuffer is composed.
  if (const size_t gb_pos = text.find(kGBufferNormalAnchor); gb_pos != std::string::npos) {
    text.replace(gb_pos, kGBufferNormalAnchor.size(), "oC1 = GbRt1Encode(PomPerturbNormal(gbN, pomRes));");
  }

  // Apply POM self-shadowing, micro-cavity, and debug overlay right before ALPHA_TEST.
  const size_t tail_pos = text.find(kAlphaTestAnchor);
  if (tail_pos == std::string::npos) {
    return fail("pom: missing ALPHA_TEST anchor in " + std::string(spec->name));
  }
  text.insert(tail_pos, "\toC0.xyz = PomFinalizeColor(oC0.xyz, pomRes, pomOrigUv, iPos);\n");

  result.ok = true;
  result.hlsl = std::move(text);
  return result;
}

VariantDef MakePomVariant() {
  VariantDef def;
  def.feature = kFeaturePom;
  def.name = "pom";
  def.version = kPomVersion;
  def.vertex = false;
  for (const PomShaderSpec& s : kPomShaders) {
    def.pixel_name_suffixes.emplace_back(s.name);
  }
  def.transform = [](const VariantShader& shader, std::string_view hlsl, const StageContext& ctx) {
    return TransformPomHlsl(shader, hlsl, ctx);
  };
  return def;
}

}  // namespace larecomp::shaderpack
