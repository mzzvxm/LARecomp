Texture2D<float> g_depth : register(t0);
Texture2D<float4> g_view_normal : register(t1);
#if WORLD_AO_GUIDES
Texture2D<float2> g_receiver : register(t5);
Texture2D<float4> g_vehicles : register(t6);
Texture2D<float> g_world_depth : register(t7);
#endif
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> g_motion : register(u2);
#if BOUNCE_LIVE_GUIDES
#ifdef __spirv__
[[vk::image_format("rgb10_a2")]]
#endif
RWTexture2D<float4> g_normal_roughness : register(u3);
#else
#ifdef __spirv__
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint> g_normal_roughness : register(u3);
#endif
#ifdef __spirv__
[[vk::image_format("r32f")]]
#endif
RWTexture2D<float> g_view_z : register(u4);

struct GuidePush
{
    float4 previous_view[3];
    float4 world_axes[3]; // The first two W lanes hold the current sample UV offset.
    float4 current_ray;
    float4 previous_lens;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<GuidePush> g_push;
#else
ConstantBuffer<GuidePush> g_push : register(b0, space1);
#endif

void StoreNormalGuide(uint2 p, float3 normal, float roughness)
{
    // Project onto the unit octahedron. Rotate its equatorial diamond so
    // the two stored coordinates independently span the UNORM square.
    const float equator = dot(abs(normal), float3(1.0, 1.0, 1.0));
    const float2 diagonal = float2(normal.y + normal.x, normal.y - normal.x);
    const float2 xy = 0.5 + diagonal / (2.0 * equator);
    // The center of the third lane separates the hemispheres. Even a
    // perfectly smooth surface needs a nonzero magnitude to keep that sign.
    const float half_bin_guard = 3.0 / 1024.0;
    const float hemisphere = normal.z < 0.0 ? -1.0 : 1.0;
    const float z = 0.5 + 0.5 * hemisphere * max(half_bin_guard, roughness);
    const uint3 q = uint3(round(saturate(float3(xy, z)) * 1023.0));
#if BOUNCE_LIVE_GUIDES
    g_normal_roughness[p] = float4(float3(q) / 1023.0, 0.0);
#else
    g_normal_roughness[p] = q.x | (q.y << 10) | (q.z << 20);
#endif
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 size;
    g_depth.GetDimensions(size.x, size.y);
    const uint2 p = id.xy;
    if (any(p >= size)) return;

    const float4 receiver = g_view_normal.Load(int3(p, 0));
#if CITY_SUN_GUIDES
    const float depth = receiver.r > 0.0 ? asfloat(asuint(g_depth.Load(int3(p, 0))) & ~7u) : 0.0;
    const float4 guide = float4(receiver.gba, 1.0);
#elif WORLD_AO_GUIDES
    const float depth = receiver.w > 0.0 ? asfloat(asuint(g_depth.Load(int3(p, 0))) & ~7u) : 0.0;
    const float4 guide = float4(receiver.xyz, 1.0);
#else
    const float depth = g_depth.Load(int3(p, 0));
    const float4 guide = receiver;
#endif
    if (!(depth > 0.0) || !isfinite(depth))
    {
        g_motion[p] = 0.0;
        StoreNormalGuide(p, float3(0.0, 1.0, 0.0), 1.0);
        g_view_z[p] = 65504.0;
        return;
    }

    const float2 center = (float2(p) + 0.5) / float2(size);
#if WORLD_AO_GUIDES
    const uint tap = uint(receiver.w) - 1u;
    uint2 full_size;
    g_world_depth.GetDimensions(full_size.x, full_size.y);
    const uint2 first = all((full_size + 1u) / 2u == size) ? p * 2u : (p * full_size) / size;
    const uint2 span = uint2(full_size.x > size.x, full_size.y > size.y);
    const uint2 sample_pixel = min(first + uint2(tap & 1u, tap >> 1u) * span, full_size - 1u);
    const float2 sample_center = (float2(sample_pixel) / abs(g_push.world_axes[2].w) + 0.5) / float2(size);
#else
    const float2 sample_center = center;
#endif
    const float2 ndc = sample_center * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 current = float4(depth * (ndc * g_push.current_ray.xy + g_push.current_ray.zw), depth, 1.0);
    float3 previous = float3(dot(g_push.previous_view[0], current), dot(g_push.previous_view[1], current),
                             dot(g_push.previous_view[2], current));
#if WORLD_AO_GUIDES
    const bool vehicle = (asuint(g_depth.Load(int3(p, 0))) & 1u) != 0u;
    if (vehicle) {
        const uint vehicle_id = uint(g_receiver.Load(int3(p, 0)).x);
        uint tw, th;
        g_vehicles.GetDimensions(tw, th);
        if (g_push.world_axes[2].w < 0.0 || vehicle_id == 0u || vehicle_id >= th || tw < 4u ||
            g_vehicles.Load(int3(3, vehicle_id, 0)).x < 0.5) {
            previous.z = -1.0;
        } else {
            previous = float3(dot(g_vehicles.Load(int3(0, vehicle_id, 0)), current),
                              dot(g_vehicles.Load(int3(1, vehicle_id, 0)), current),
                              dot(g_vehicles.Load(int3(2, vehicle_id, 0)), current));
        }
    }
#endif
    const float2 current_uv = center + float2(g_push.world_axes[0].w, g_push.world_axes[1].w);
    // A point behind the previous camera has no previous sample. Send the
    // lookup outside the previous image while still recording its view Z.
    float2 previous_uv = float2(-1.0, -1.0);
    if (previous.z > 0.0)
    {
        const float2 old_ndc = previous.xy / previous.z * g_push.previous_lens.xy + g_push.previous_lens.zw;
        previous_uv = 0.5 + old_ndc * float2(0.5, -0.5);
    }
    const float3 motion = float3(previous_uv - current_uv, previous.z - depth);
    g_motion[p] = float4(clamp(motion, -65504.0, 65504.0), 0.0);
    g_view_z[p] = depth;

    const float3 world_normal = guide.x * g_push.world_axes[0].xyz + guide.y * g_push.world_axes[1].xyz +
                                guide.z * g_push.world_axes[2].xyz;
    StoreNormalGuide(p, world_normal, saturate(guide.w));
}
