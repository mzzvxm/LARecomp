// SIGMA accumulates a fresh disc sample even when the contact path has no history.
float SigmaSunHit(float3 origin, float3 to_sun, float3 n, float lift, uint2 pixel, uint ray_mask, float cone)
{
    const uint noiseCode = (g_push.noise.z & 1023u) | (g_push.noise.x & kCityNoiseBlueFlag);
    const float2 noise = CityRtShadowNoise(int(pixel.x), int(pixel.y), noiseCode);
    float3 sx, sy;
    Frame(to_sun, sx, sy);
    const float2 d = DiscSample(0u, 1u, noise.x, noise.y);
    const float3 direction = RayAboveReceiver(normalize(to_sun + sx * (d.x * g_push.light.w) + sy * (d.y * g_push.light.w)), n);
    return NearestSunHit(origin, direction, n, lift, pixel, ray_mask, cone);
}
