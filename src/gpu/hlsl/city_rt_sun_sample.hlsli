// An orthonormal frame about the unit vector n (Duff et al. 2017).
void Frame(float3 n, out float3 t, out float3 b)
{
    const float s = n.z >= 0.0 ? 1.0 : -1.0;
    const float a = -1.0 / (s + n.z);
    const float c = n.x * n.y * a;
    t = float3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}

// city_rt_shadow_rules.h DiscSample.
float2 DiscSample(uint k, uint rays, float noise1, float noise2)
{
    const float u = (float(k) + min(noise1, 0.9999)) / float(rays);
    const float r = sqrt(u);
    const float angle = kTwoPi * frac(noise2 + kGolden * float(k));
    return float2(r * cos(angle), r * sin(angle));
}

float3 RayAboveReceiver(float3 direction, float3 normal)
{
    const float above = dot(direction, normal);
    return above < kMinAbove ? normalize(direction + (kMinAbove - above) * normal) : direction;
}
