// Compiled into the player-local component with its pinned NRD shader config.
#include "NRD.hlsli"
#include "bindless_slots.hlsli"
#include "gbuffer_common.hlsli"

Texture2D<float4> g_textures[] : register(t0, space0);
#if BOUNCE_MS
Texture2DMS<float4> g_textures_ms[] : register(t0, space2);
#endif
Texture2D<float4> g_signal : register(t0, space1);
Texture2D<float4> g_direction : register(t1, space1);
Texture2D<float2> g_hit : register(t2, space1);
Texture2D<float> g_depth : register(t3, space1);
Texture2D<float4> g_normal : register(t4, space1);
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> g_output : register(u5, space1);
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> g_output_direction : register(u6, space1);

struct BouncePush
{
    uint4 sizes;  // bounce width/height, render width/height
    uint4 slots;  // raw depth, RT1, RT2, AO depth with vehicle tag
    uint4 steps;  // bounce stride, AO stride, SH enabled, source sample
    float4 hit;   // REBLUR A/B/C and trace reach
    float4 lin;
    float4 right;
    float4 up;
    float4 forward;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<BouncePush> g;
#else
ConstantBuffer<BouncePush> g : register(b0, space3);
#endif

[numthreads(8, 8, 1)]
void Pack(uint3 id : SV_DispatchThreadID)
{
    int2 p = id.xy;
    if (any(id.xy >= g.sizes.xy)) return;
    float z = g_depth[p];
    float2 hit = g_hit[p];
    float4 sh1 = 0.0f;
    float4 packed = 0.0f;
    if (z > 0.0f && hit.y > 0.0f)
    {
        // The traced signal still contains the probe contribution on a miss.
        float distance = min(hit.x, g.hit.w);
        float normalized = REBLUR_FrontEnd_GetNormHitDist(distance, z, g.hit.xyz, 1.0f);
        float3 irradiance = g_signal[p].rgb;
        if (g.steps.z != 0u)
            packed = REBLUR_FrontEnd_PackSh(irradiance, normalized, normalize(g_direction[p].xyz), sh1, true);
        else
            packed = REBLUR_FrontEnd_PackRadianceAndNormHitDist(irradiance, normalized, true);
    }
    g_output[p] = packed;
    if (g.steps.z != 0u) g_output_direction[p] = sh1;
}

float4 Surface(uint slot, int2 p, bool multisampled)
{
#if BOUNCE_MS
    if (multisampled) return g_textures_ms[BindlessTextureMSIndex(slot)].Load(p, g.steps.w);
#endif
    return g_textures[BindlessTexture2DIndex(slot)].Load(int3(p, 0));
}

[numthreads(8, 8, 1)]
void Resolve(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= g.sizes.zw)) return;
    int2 p = id.xy;
    float2 rt1 = Surface(g.slots.y, p, true).xy;
    float depth = Surface(g.slots.x, p, true).x;
    int2 ao = min(p / int(g.steps.y), int2(g.sizes.xy) - 1);
    uint tag = asuint(Surface(g.slots.w, ao, false).x);
    float ndc = 1.0f - saturate(depth);
    float z = (g.lin.z - ndc * g.lin.w) / (g.lin.x - ndc * g.lin.y);
    if (!GbRt1Valid(rt1) || !(Surface(g.slots.z, p, true).a > 0.0f) ||
        (tag & 1u) != 0u || !(depth > 0.0f && z > 0.0f && z < 60000.0f))
    {
        g_output[p] = 0.0f;
        return;
    }
    if (g.steps.z == 0u)
    {
        g_output[p] = float4(REBLUR_BackEnd_UnpackRadianceAndNormHitDist(g_signal[p]).rgb, g_depth[p] > 0.0f);
        return;
    }

    float3 n = GbRt1Decode(rt1);
    float3 view_normal = float3(dot(n, g.right.xyz), dot(n, g.up.xyz), dot(n, g.forward.xyz));
    float2 grid = (float2(p) + 0.5f) / float(g.steps.x) - 0.5f;
    int2 first = int2(floor(grid));
    float4 sh0 = 0.0f;
    float3 sh1 = 0.0f;
    float total = 0.0f;
    for (int y = 0; y < 2; ++y)
    {
        for (int x = 0; x < 2; ++x)
        {
            int2 tap = clamp(first + int2(x, y), int2(0, 0), int2(g.sizes.xy) - 1);
            float tap_z = g_depth[tap];
            float delta = abs(tap_z - z) / max(0.02f * z, 0.05f);
            if (!(tap_z > 0.0f) || delta > 3.0f) continue;
            float2 bilinear = 1.0f - abs(grid - float2(first + int2(x, y)));
            float agree = saturate(abs(dot(view_normal, g_normal[tap].xyz)));
            float weight = bilinear.x * bilinear.y * exp(-delta * delta) * agree * agree * agree * agree;
            sh0 += weight * g_signal[tap];
            sh1 += weight * g_direction[tap].xyz;
            total += weight;
        }
    }
    float3 irradiance = 0.0f;
    if (total > 1.0e-5f)
        irradiance = NRD_SG_ResolveDiffuse(REBLUR_BackEnd_UnpackSh(sh0 / total, sh1 / total),
                                          n, -g.forward.xyz, 1.0f);
    // GiApply still applies the receiver's material, field mix and light ceiling.
    g_output[p] = float4(irradiance, saturate(total));
}
