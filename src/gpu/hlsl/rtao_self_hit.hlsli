#ifndef MCLA_GPU_RTAO_SELF_HIT_HLSLI
#define MCLA_GPU_RTAO_SELF_HIT_HLSLI

static const float kSelfCos = 0.85;

bool SelfHit(uint instance, uint primitive, float2 bary, float3x4 object_to_world,
             float3 direction, uint own_instance, uint own_primitive, float3 own_normal)
{
    if (instance != own_instance)
        return false;
    if (primitive == own_primitive)
        return true;
    const float3 hit_normal = CarRtHitNormal(instance, primitive, bary, object_to_world, direction);
    return dot(hit_normal, hit_normal) > 0.25 && dot(hit_normal, own_normal) > kSelfCos;
}

#endif
