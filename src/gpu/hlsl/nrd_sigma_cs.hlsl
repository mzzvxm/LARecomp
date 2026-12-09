#include "NRD.hlsli"
#include "nrd_sigma_limits.hlsli"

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

struct SigmaLight { float tangent; };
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
    // Below half the fitted radius, the fixed taps collapse the narrow ramp.
    const float radiusWeight = max(g_legacy.Load(int3(id.xy, 0)).a, 0.5);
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
