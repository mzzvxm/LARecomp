#include "NRD.hlsli"
#include "nrd_sigma_limits.hlsli"
#include "nrd_sigma_pair.hlsli"

Texture2D<float> g_signal : register(t0);
Texture2D<float4> g_legacy : register(t1);
#ifdef __spirv__
[[vk::image_format("r16f")]]
#endif
RWTexture2D<float> g_penumbra : register(u2);
#ifdef __spirv__
[[vk::image_format("rgba8")]]
#endif
RWTexture2D<float4> g_resolved : register(u2);

Texture2D<float4> g_local_hit : register(t3);
Texture2D<float> g_local_depth : register(t4);

struct SigmaLight {
    float tangent;
#if LOCAL_SIGMA
    uint channel;
#endif
};
#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<SigmaLight> g_light;
#else
ConstantBuffer<SigmaLight> g_light : register(b0, space1);
#endif

[numthreads(8, 8, 1)]
void Pack(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    g_penumbra.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) return;
    // The trace uses zero for an excluded receiver and FP16 max for a miss.
    // The packer halves its input product. Expand the physical disc radius by 1.5
    // to match the disc's 10–90% edge with SIGMA's weighted spatial samples.
    const float diameter = 2.0 * g_light.tangent;
    const float radiusWeight = g_legacy.Load(int3(id.xy, 0)).a;
    g_penumbra[id.xy] = SIGMA_FrontEnd_PackPenumbra(g_signal.Load(int3(id.xy, 0)), kSigmaDiscFit * diameter * radiusWeight);
}

[numthreads(8, 8, 1)]
void Resolve(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    g_resolved.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) return;
    float4 legacy = g_legacy.Load(int3(id.xy, 0));
    if (legacy.b > 0.0)
    {
        legacy.g = min(legacy.g, SIGMA_BackEnd_UnpackShadow(g_signal.Load(int3(id.xy, 0))));
    }
    g_resolved[id.xy] = float4(legacy.rgb, 1.0);
}

#if LOCAL_SIGMA
float LocalPenumbra(float4 hit)
{
    if (hit.w == 0.0 || hit.x == 65504.0) return 65504.0;
    // The carrier stores disc radius; the packer takes emitter diameter.
    return SIGMA_FrontEnd_PackPenumbra(hit.x, hit.y, 2.0 * hit.z);
}

[numthreads(8, 8, 1)]
void PackLocal(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    g_penumbra.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) return;
    g_penumbra[id.xy] = LocalPenumbra(g_local_hit.Load(int3(id.xy, 0)));
}

[numthreads(8, 8, 1)]
void ResolveLocal(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    g_resolved.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) return;
    const int3 p = int3(id.xy, 0);
    float4 visibility = g_legacy.Load(p);
    const float4 hit = g_local_hit.Load(p);
    const float viewZ = g_local_depth.Load(p);
    // A clear ray can receive the filtered ramp. For an overwide blocker the owned
    // filter supplies this receiver's visibility.
    if (hit.w > 0.0 && (hit.x == 65504.0 || LocalPenumbra(hit) * g_light.tangent <= kSigmaKernelPixels * viewZ))
    {
        const uint channel = g_light.channel & 3u;
        const float filtered = SIGMA_BackEnd_UnpackShadow(g_signal.Load(p));
        visibility[channel] = (g_light.channel & 4u) != 0u ? SigmaPairVisibility(visibility[channel], filtered) : filtered;
    }
    else if (hit.w == 0.0 && viewZ > 0.0 && (g_light.channel & 8u) != 0u)
    {
        const uint channel = g_light.channel & 3u;
        visibility[channel] = (g_light.channel & 4u) != 0u ? SigmaPairVisibility(visibility[channel], 1.0) : 1.0;
    }
    g_resolved[id.xy] = visibility;
}
#endif
