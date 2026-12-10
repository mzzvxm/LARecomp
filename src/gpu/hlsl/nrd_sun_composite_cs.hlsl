// Compose separate near- and far-blocker SIGMA results on the trace grid.
Texture2D<float4> g_fine : register(t0);
Texture2D<float4> g_coarse : register(t1);
Texture2D<float> g_fine_depth : register(t2);
Texture2D<float> g_coarse_depth : register(t3);
#ifdef __spirv__
[[vk::image_format("rgba8")]]
#endif
RWTexture2D<float4> g_result : register(u4);
#ifdef __spirv__
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint> g_coverage : register(u5);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 fineSize, coarseSize;
    g_result.GetDimensions(fineSize.x, fineSize.y);
    g_coarse.GetDimensions(coarseSize.x, coarseSize.y);
    if (any(id.xy >= fineSize)) return;

    const int2 p = int2(id.xy);
    const float4 fine = g_fine.Load(int3(p, 0));
    const float z = asfloat(asuint(g_fine_depth.Load(int3(p, 0))) & ~7u);
    if (!(fine.b > 0.0 && z > 0.0 && z < 60000.0))
    {
        g_result[p] = fine;
        g_coverage[p] = 1u;
        return;
    }

    const float2 position = (float2(p) + 0.5) * float2(coarseSize) / float2(fineSize) - 0.5;
    const int2 base = int2(floor(position));
    const float tolerance = max(0.05, 0.02 * z);
    float sum = 0.0, shadow = 0.0;
    for (int y = 0; y < 2; ++y)
    {
        for (int x = 0; x < 2; ++x)
        {
            const int2 q = clamp(base + int2(x, y), int2(0, 0), int2(coarseSize) - 1);
            const float coarseZ = asfloat(asuint(g_coarse_depth.Load(int3(q, 0))) & ~7u);
            const float4 coarse = g_coarse.Load(int3(q, 0));
            const float delta = abs(coarseZ - z) / tolerance;
            if (!(coarse.b > 0.0 && coarseZ > 0.0 && delta <= 3.0)) continue;
            const float2 bilinear = saturate(1.0 - abs(position - float2(base + int2(x, y))));
            const float weight = bilinear.x * bilinear.y * exp(-delta * delta);
            sum += weight;
            shadow += weight * coarse.g;
        }
    }
    g_coverage[p] = sum > 1.0e-5 ? 1u : 0u;
    g_result[p] = sum > 1.0e-5 ? float4(fine.r, min(fine.g, shadow / sum), fine.ba) : fine;
}
