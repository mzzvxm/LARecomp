// MCLA GPU renderer -- the city's ray traced sun shadows (city_rt_shadow.h, city_rt_shadow_rules.h).
//
// Run inside the occlusion's passes (ao.cpp Run), after the car's ray traced occlusion and before the visibility pass and the contact march, when this frame's top
// level structure exists (car_rt_scene.h: view space, x right, y up, z forward, the AO's: ao_common.hlsli AoViewPos) and holds the city's sectors beside the cars
// (city_rt_scene.h: instance mask CITY_RT_MASK_CITY). One thread is one pixel of the occlusion's linear depth image (level 0, R32_FLOAT at the traced size, the vehicle
// bit in its lowest bit) and writes the pixel of the output image of the same size (R8G8B8A8_UNORM), in the layout car_rt_ao_cs.hlsl writes so that the contact march
// reads it as it reads the car's:
//
//   r  1 (the occlusion is not this pass's)
//   g  the sun's open share: the share of the pixel's rays toward the sun that meet nothing, 1 lit .. 0 in shadow
//   b  1 where the pixel was traced, else 0
//   a  1
//
// THE RAYS. From the pixel's surface (the depth's view position, lifted off it along its normal by the rule of city_rt_shadow_rules.h Lift) `rays` rays go toward the sun,
// each to its own place of the sun's disc (DiscSample: the disc's area stratified over the rays, turned by the pixel's noise), as long as RayLength says. Where a ray meets
// a triangle of the city or of a car it is blocked; the visibility is the share that is not. A surface that faces away from the sun (cosine below kSunFacingLow) writes 1: the lit
// shaders' own N.L has darkened it, and the contact march applies this only on the sun's share of the light. Pixels beyond the push's range are 1 too (the host's range:
// where the structures are the hi detail the game drew, city_rt_rules.h SafeReceiverRange).
//
// THE CARS. The production trace covers vehicle receivers too. The contact pass combines the traced city and car visibility
// with its existing car map and screen-space signal. The geometry census still measures the city against world pixels.
// The rays hit the city and the cars' body, tyres and other cars (the push's mask), so the player's car shadows the road here too.
//
// ALPHA TESTED triangles (the pack's second geometry of a sector) come up as candidates: the push's AlphaMode says whether they block (city_rt_shadow_rules.h). In the EXACT mode (the
// default) a candidate of the city decodes its own UV from the hit data's corner streams (t6..t9 of the ray tracing set, hlsl/city_hit_common.hlsli) and reads the alpha of its
// material's diffuse texture, resident through the bindless set (hlsl/city_hit_alpha.hlsli): the ray is blocked where the alpha reaches the reference (bits 12-19 of the flags), and goes
// through the holes. Where that cannot be read (no hit data, the texture is not resident yet) the candidate follows the stochastic rule: today's behaviour.
//
// The diagnostic mode (kFlagCheck, mcla_gpu_city_rt_check) traces one ray from the view-space origin through each city pixel (excluding vehicles,
// not the sky) against the city's instances alone; its hit's distance is compared with the pixel's (the structures' geometry, the camera and the matrices are right when the
// two agree to a centimetre: the same proof the car check makes). The counters are in the stats buffer (city_rt_shadow_rules.h kStat*: pixels, hits, within 1 and 5 percent,
// misses, hits on the lod and on the hi detail, and a histogram of the relative error); with kFlagView the picture's g shows it (1 within 1 percent, 0.5 within 5, 0 else).
//
// Layout (city_rt_shadow.cpp), the car check's shape: set 0 the bindless texture set (t0, space0: the depth image and the car image by their slots), set 1 this pass's own
// (u0 the image, u1 the counters, space1), set 2 the car RT set (hlsl/car_rt_common.hlsli, CAR_RT_SPACE 2), the push range at (b0, space3; a Vulkan push constant block).
// Shader Model 6.5 (DXIL), SPIR-V 1.5 for Vulkan 1.2 (VK_KHR_ray_query).

#include "bindless_slots.hlsli"

#define CAR_RT_SPACE 2
#include "car_rt_common.hlsli"
#include "cabin_shadow_rules.hlsli"
#include "city_rt_pane.hlsli"
#include "rt_ray_bounds.hlsli"
#if CITY_RT_SIGMA
#include "nrd_sigma_limits.hlsli"
static const uint kFlagSigmaClear = 1u << 6;
static const uint kFlagSigmaFallback = 1u << 7;
static const uint kStatSigmaTrace = 29u;
static const uint kStatSigmaOverBound = 30u;
#endif

#define CITY_RT_MASK_CITY 0x80  // city_rt_rules.h kMaskCity: the one bit of the instance mask the car scene does not use

Texture2D<float4> g_textures[] : register(t0, space0);

// The hit data (the car scene's set at registers t6..t9: the pool, the sector, material and texture tables) and the cut-outs' alpha through the bindless textures. A slot differs from a
// lane to a lane (each ray meets its own fence), so the index is non uniform.
#define CITY_HIT_SPACE 2
#define CITY_HIT_ALPHA_TEXEL(slot, texel, level) g_textures[NonUniformResourceIndex(BindlessTexture2DIndex((slot) & 0x7FFFFFFFu))].Load(int3(texel, int(level))).w
#include "city_hit_alpha.hlsli"
#include "city_rt_shadow_noise.hlsli"
#ifdef __spirv__
// Vulkan takes the format of a storage image from the shader: the image is R8G8B8A8_UNORM (city_rt_shadow.cpp EnsureOutput).
[[vk::image_format("rgba8")]]
#endif
RWTexture2D<float4> g_output : register(u0, space1);
RWByteAddressBuffer g_stats : register(u1, space1);
#if CITY_RT_SIGMA
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> g_distance : register(u2, space1);
#endif

struct CityRtShadowPush
{
    // x the linear depth image's bindless slot, y and z the image's width and height, w the flags (city_rt_shadow_rules.h kFlag*): bits 0-3 the rays a pixel, bits 4-5 the
    // AlphaMode, bit 8 the car image is given, bits 12-19 the exact alpha's reference (unorm8), bit 28 the exact alpha's statistics and picture, bit 29 the check's picture, bit 30 the check
    uint4 slots;
    // x the frame's shift of the noise (low 10 bits; 0: a fixed pattern) and bit 29, the blue noise tile (ao_stable.h kBlueNoiseFlag: city_rt_shadow_noise.hlsli), y the ray mask (CITY_RT_MASK_CITY | the cars' parts), z the frame serial (the alpha hash), w the car image's slot
    uint4 noise;
    // x, y tan of the half field of view (the depth image's lens), z the rays' length in metres, w the range: a pixel beyond it is 1
    float4 lens;
    // xyz the direction to the sun in view space (unit), w the tangent of the sun disc's radius (the real sun's times the setting)
    // Optional conservative bounds of the TLAS used by this frame.
    float4 bounds_min;
    float4 bounds_max;
    float4 light;
    // The player's car's own box in view space, used where kFlagPaneBox is set (the camera is outside the car and its box is known: city_rt_pane_rules.h FillPush): car_centre xyz the centre and w
    // the half size along the box's first axis; car_frame x and y the bits of the half sizes along the other two, z and w the quaternion that turns the box's axes into view space, two signed 16 bit pairs
    float4 car_centre;
    uint4 car_frame;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<CityRtShadowPush> g_push;
#else
ConstantBuffer<CityRtShadowPush> g_push : register(b0, space3);
#endif

// city_rt_shadow_rules.h: the numbers, in step with it (the unit test reads this file and compares).
static const float kSky = 60000.0;            // what the depth chain holds for the sky (ao_common.hlsli kAoSky)
static const float kTwoPi = 6.283185307179586;
static const float kGolden = 0.6180339887;
static const float kSunFacingLow = 0.03;
static const float kLiftFloor = 0.006;
static const float kLiftPixels = 3.0;
static const float kLiftCap = 0.4;
static const float kAlphaCoverage = 0.5;
static const float kMinAbove = 0.08;          // a ray is kept at least this far (as a cosine) above the point's tangent plane
static const float kCheckTMin = 0.01;
static const uint kFlagCarImage = 1u << 8;
static const uint kFlagVehicleReceivers = 1u << 9;
static const uint kFlagPaneBox = 1u << 21;
static const uint kFlagDentSkip = 1u << 22;
static const uint kFlagSelective = 1u << 11;
static const uint kFlagBounds = 1u << 10;
static const uint kFlagAlphaRefShift = 12;
static const uint kFlagAlphaStats = 1u << 28;
static const uint kFlagView = 1u << 29;
static const uint kFlagCheck = 1u << 30;
static const uint kFlagDistanceView = 1u << 31;
static const float kSunRayMiss = 65504.0;
static const float kDistanceViewMetres = 8.0;
static const uint kStatPixels = 0;
static const uint kStatHit = 1;
static const uint kStatWithin1 = 2;
static const uint kStatWithin5 = 3;
static const uint kStatNoHit = 4;
static const uint kStatLod = 5;
static const uint kStatHi = 6;
static const uint kStatHistogram = 8;
static const uint kStatAlphaCandidates = 24;
static const uint kStatAlphaExact = 25;
static const uint kStatAlphaBlocked = 26;
static const uint kStatAlphaPassed = 27;
static const uint kStatAlphaFallback = 28;
static const uint kStatAlphaLevels = 32;
static const uint kAlphaLevelBins = 8;
static const uint kPathCandidate = 1;
static const uint kPathFallback = 2;
static const uint kPathExact = 4;
static const float kViewNoCandidate = 1.0;
static const float kViewExact = 0.7;
static const float kViewFallback = 0.35;
static const uint kInstanceCity = 0x800000;  // city_rt_rules.h kInstanceIdFlag: the InstanceID of a city structure has it
static const uint kHistogramBins = 16;
static const float kHistogramStep = 0.005;

// city_rt_shadow_rules.h Pcg and Hash01.
uint Pcg(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float Hash01(uint x, uint y, uint primitive, uint frame)
{
    return float(Pcg(x ^ Pcg(y ^ Pcg(primitive ^ Pcg(frame)))) >> 8) * (1.0 / 16777216.0);
}

float LoadDepth(int2 p)
{
    return g_textures[BindlessTexture2DIndex(g_push.slots.x)].Load(int3(p, 0)).x;
}

// The view-space position of the pixel centre `centre` (in pixels of an image `size` wide and high) at distance t (ao_common.hlsli AoViewPos).
float3 ViewPos(float2 centre, float2 size, float t)
{
    const float2 uv = (centre + float2(g_push.bounds_min.w, g_push.bounds_max.w)) / size;
    return float3((uv.x * 2.0 - 1.0) * g_push.lens.x * t, (1.0 - uv.y * 2.0) * g_push.lens.y * t, t);
}

// The view-space normal from the depth image (ao_common.hlsli AoNormalFromImage: the neighbour on each axis whose depth is nearer to the pixel's).
float3 NormalFromDepth(int2 p, int2 size, float tc, float3 pc)
{
    const int2 last = size - 1;
    const int2 pl = int2(max(p.x - 1, 0), p.y);
    const int2 pr = int2(min(p.x + 1, last.x), p.y);
    const int2 pt = int2(p.x, max(p.y - 1, 0));
    const int2 pb = int2(p.x, min(p.y + 1, last.y));
    const float tl = LoadDepth(pl);
    const float tr = LoadDepth(pr);
    const float tt = LoadDepth(pt);
    const float tb = LoadDepth(pb);
    const float2 fs = float2(size);
    const float3 h = abs(tl - tc) < abs(tr - tc) ? pc - ViewPos(float2(pl) + 0.5, fs, tl) : ViewPos(float2(pr) + 0.5, fs, tr) - pc;
    const float3 v = abs(tt - tc) < abs(tb - tc) ? ViewPos(float2(pt) + 0.5, fs, tt) - pc : pc - ViewPos(float2(pb) + 0.5, fs, tb);
    const float3 n = cross(v, h);
    const float len = length(n);
    return len > 1e-20 ? n / len : float3(0.0, 0.0, -1.0);
}

#include "city_rt_sun_sample.hlsli"

// city_rt_shadow_rules.h AcceptCandidate: what a cut-out candidate does. Mode 0 never blocks, 1 always, 2 by the hash of the pixel, the triangle and the frame, 3 (exact) by the alpha it
// read against the reference, and by the hash where it could not read one.
bool AcceptCandidate(uint mode, bool known, float alpha, float reference, float hash)
{
    if (mode == 3u && known)
    {
        return CityHitAlphaBlocks(alpha, reference);
    }
    if (mode == 0u)
    {
        return false;
    }
    if (mode == 1u)
    {
        return true;
    }
    return hash < kAlphaCoverage;
}

// Find a blocker within t_max. The visibility rays stop at any hit. The distance ray keeps searching for the closest accepted triangle.
// A candidate of an alpha tested geometry (the city's second geometry of a structure) is a blocker by the push's AlphaMode (AcceptCandidate).
// `cone` is the width in metres of the pixel the ray started from; the width the alpha is read at
// is that plus the sun disc's spread over the distance the ray travelled to the candidate. `path` collects what happened for the exact alpha's picture (kPath*).
bool TraceSunRay(float3 origin, float3 direction, float t_max, uint ray_mask, uint2 pixel, uint salt, float cone, uint ray_flags,
                 inout uint path, out float hit_distance)
{
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0;
    ray.TMax = t_max;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(gCarRtTlas, ray_flags, ray_mask, ray);
    const uint flags = g_push.slots.w;
    const uint mode = (flags >> 4) & 3u;
    const float reference = float((flags >> kFlagAlphaRefShift) & 255u) * (1.0 / 255.0);
    const bool stats = (flags & kFlagAlphaStats) != 0u;
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            bool known = false;
            float alpha = 1.0;
            uint level = 0u;
            const uint instance = query.CandidateInstanceID();
            if (mode == 3u && (instance & kInstanceCity) != 0u)
            {
                const float width = cone + 2.0 * query.CandidateTriangleRayT() * g_push.light.w;
                const CityHitAlpha a = CityHitAlphaOfCandidate(instance, query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics(), width);
                known = a.known != 0u;
                alpha = a.alpha;
                level = a.level;
            }
            float hash = 0.0;
            if (mode >= 2u && !known)
            {
                hash = Hash01(pixel.x, pixel.y, query.CandidatePrimitiveIndex() + 7919u * salt, g_push.noise.z);
            }
            const bool accept = AcceptCandidate(mode, known, alpha, reference, hash);
            path |= kPathCandidate | (known ? kPathExact : kPathFallback);
            if (stats)
            {
                uint ignored;
                g_stats.InterlockedAdd(kStatAlphaCandidates * 4u, 1u, ignored);
                if (known)
                {
                    g_stats.InterlockedAdd(kStatAlphaExact * 4u, 1u, ignored);
                    g_stats.InterlockedAdd((accept ? kStatAlphaBlocked : kStatAlphaPassed) * 4u, 1u, ignored);
                    g_stats.InterlockedAdd((kStatAlphaLevels + min(level, kAlphaLevelBins - 1u)) * 4u, 1u, ignored);
                }
                else
                {
                    g_stats.InterlockedAdd(kStatAlphaFallback * 4u, 1u, ignored);
                }
            }
            if (accept)
            {
                query.CommitNonOpaqueTriangleHit();
            }
        }
    }
    const bool hit = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    hit_distance = hit && ray_flags == RAY_FLAG_NONE ? query.CommittedRayT() : kSunRayMiss;
    return hit;
}

float NearestSunHit(float3 origin, float3 direction, float3 normal, float lift, uint2 pixel, uint ray_mask, float cone)
{
    uint path = 0u;
    float distance;
    if (!TraceSunRay(origin, direction, g_push.lens.z, ray_mask, pixel, 0u, cone,
                     RAY_FLAG_NONE, path, distance)) return kSunRayMiss;
    // Penumbra width uses the distance from the shaded surface to the hit.
    return length(normal * lift + direction * distance);
}

#if CITY_RT_SIGMA
#include "city_rt_sigma_sample.hlsli"
void StoreSigmaDistance(uint2 pixel, float4 value) { g_distance[pixel] = value; }
#endif

float DistanceViewValue(float distance)
{
    // Code 0 marks excluded receivers, 255 misses, and 1 through 254 encode 0 to 8 metres.
    return distance == kSunRayMiss ? 1.0 : (1.0 + 253.0 * saturate(distance / kDistanceViewMetres)) / 255.0;
}

float4 TraceSun(uint2 pixel, uint2 size, float t, float3 p, float car_visibility, uint ray_mask)
{
    const bool distance_view = (g_push.slots.w & kFlagDistanceView) != 0u;
    const float3 to_sun = g_push.light.xyz;
    float3 n = NormalFromDepth(int2(pixel), int2(size), t, p);
    if (dot(n, p) > 0.0)
    {
        n = -n;  // facing the camera
    }
    if (dot(n, to_sun) <= kSunFacingLow)
    {
#if CITY_RT_SIGMA
        StoreSigmaDistance(pixel, 0.0);
#endif
        return float4(1.0, distance_view ? 0.0 : 1.0, 0.0, 1.0);
    }
    const float footprint_unit = 2.0 * g_push.lens.y / float(size.y);
    const float lift = min(kLiftFloor + kLiftPixels * footprint_unit * t, kLiftCap);
    const float3 origin = p + n * lift;
    // The width of the pixel the rays start from, in metres: what the exact alpha's level starts at.
    const float cone = footprint_unit * t;
#if CITY_RT_SIGMA
    {
        const float distance = SigmaSunHit(origin, to_sun, n, lift, pixel, ray_mask, cone);
        StoreSigmaDistance(pixel, float4(distance, n));
        const float radiusPixels = SigmaProjectedRadius(distance, g_push.light.w, t, g_push.lens.y, float(size.y));
        const float excess = distance < kSunRayMiss && isfinite(radiusPixels) && SunGridOverBound(radiusPixels)
            ? radiusPixels : 0.0;
        const float waveExcess = WaveActiveMax(excess);
        if (WaveIsFirstLane() && waveExcess > 0.0)
        {
            uint ignored;
            g_stats.InterlockedMax(kStatSigmaOverBound * 4u, asuint(waveExcess), ignored);
        }
        return float4(1.0, 1.0, 1.0, kSigmaSampledDiscWeight);
    }
#else
    if (distance_view)
    {
        return float4(1.0, DistanceViewValue(NearestSunHit(origin, RayAboveReceiver(to_sun, n), n, lift, pixel, ray_mask, cone)), 1.0, 1.0);
    }
    const uint rays = clamp(g_push.slots.w & 0xFu, 1u, 8u);
#endif
#if !CITY_RT_SIGMA
    const float2 noise = CityRtShadowNoise(int(pixel.x), int(pixel.y), g_push.noise.x);
    float3 sx;
    float3 sy;
    Frame(to_sun, sx, sy);
    uint path = 0u;
    uint blocked = 0u;
    const bool selective = (g_push.slots.w & kFlagSelective) != 0u;
    const bool clip = (g_push.slots.w & kFlagBounds) != 0u;
    [loop]
    for (uint k = 0u; k < rays; ++k)
    {
        if (selective && float(k - blocked) / float(rays) >= car_visibility) {
            return float4(1.0, car_visibility, 1.0, 1.0);
        }
        const float2 d = DiscSample(k, rays, noise.x, noise.y);
        const float3 direction = RayAboveReceiver(normalize(to_sun + sx * (d.x * g_push.light.w) + sy * (d.y * g_push.light.w)), n);
        const float reach = clip ? RtClippedLength(g_push.bounds_min.xyz, g_push.bounds_max.xyz, origin, direction, g_push.lens.z) : g_push.lens.z;
        float unused_distance;
        if (reach >= 0.0f && TraceSunRay(origin, direction, reach, ray_mask, pixel, k, cone, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, path, unused_distance))
        {
            ++blocked;
        }
    }
    // The exact alpha's picture (mcla_gpu_city_rt_alpha_view): which way the pixel's rays went through the cut-outs, in the place of the visibility.
    if ((g_push.slots.w & kFlagAlphaStats) != 0u)
    {
        return float4(1.0, path == 0u ? kViewNoCandidate : ((path & kPathFallback) != 0u ? kViewFallback : kViewExact), 1.0, 1.0);
    }
    return float4(1.0, 1.0 - blocked / float(rays), 1.0, 1.0);
#endif
}

// The check's pixel: the primary ray against the city's instances alone. x the error class (0 not looked at, 1 hit, 2 within 1 percent, 3 within 5 percent, 4 no hit),
// y the relative error, z 1 for a hit on a lod structure.
struct CheckResult
{
    uint kind;
    float error;
    bool lod;
};

CheckResult CheckPixel(uint2 pixel, uint2 size, float t)
{
    CheckResult r;
    r.kind = 4u;
    r.error = 1.0;
    r.lod = false;
    const float2 uv = (float2(pixel) + 0.5) / float2(size);
    RayDesc primary;
    primary.Origin = float3(0.0, 0.0, 0.0);
    primary.Direction = float3((uv.x * 2.0 - 1.0) * g_push.lens.x, (1.0 - uv.y * 2.0) * g_push.lens.y, 1.0);
    primary.TMin = kCheckTMin;
    primary.TMax = t * 1.5 + 2.0;
    RayQuery<RAY_FLAG_NONE> first;
    first.TraceRayInline(gCarRtTlas, RAY_FLAG_NONE, CITY_RT_MASK_CITY, primary);
    while (first.Proceed())
    {
        if (first.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            first.CommitNonOpaqueTriangleHit();  // the check counts the geometry, alpha tested or not
        }
    }
    if (first.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
    {
        return r;
    }
    const float error = abs(first.CommittedRayT() - t) / max(t, 0.01);
    r.error = error;
    r.kind = error <= 0.01 ? 2u : (error <= 0.05 ? 3u : 1u);
    r.lod = (first.CommittedInstanceID() & 1u) != 0u;
    return r;
}

// The nearest part of the player's car (body, glass) on the ray from the camera along `direction` between tmin and tmax: the distance and the instance table's flags (city_rt_pane.hlsli PaneCast).
PaneHit PaneCast(float3 direction, float tmin, float tmax)
{
    RayDesc primary;
    primary.Origin = float3(0.0, 0.0, 0.0);
    primary.Direction = direction;
    primary.TMin = tmin;
    primary.TMax = tmax;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> found;
    found.TraceRayInline(gCarRtTlas, RAY_FLAG_NONE, CAR_RT_MASK_BODY | CAR_RT_MASK_GLASS, primary);
    while (found.Proceed())
    {
    }
    PaneHit result;
    result.hit = found.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    result.t = 0.0;
    result.flags = 0u;
    if (result.hit)
    {
        result.t = found.CommittedRayT();
        result.flags = CarRtLoadInstance(found.CommittedInstanceIndex()).flags;
    }
    return result;
}

// A pixel of the player's cabin behind a window (city_rt_pane.hlsli): the pixel's surface lies in the player's own box, with the camera outside the car, and the nearest part of the player's car on
// the primary ray through the pixel, no further than the pixel's own depth plus the slack, is a window (CAR_RT_FLAG_SEE_THROUGH, set from the draw's pixel shader). The glass is drawn blended
// and writes the main depth (its G-buffer planes are cleared to no data), so a window pixel would trace the sun from the pane and put the
// roof's, the pillars' and the buildings' edges on the window as straight bands the game does not draw there. Such a pixel keeps the result it starts with (the car image's value, as where
// vehicles are not receivers) and is not traced. Another car seen through the windows, the car's own paint and everything else is.
bool SeenThroughPane(uint2 pixel, uint2 size, float t)
{
    if ((g_push.slots.w & kFlagPaneBox) == 0u)
    {
        return false;
    }
    return PaneSeenThrough(true, PaneFrameFromWords(g_push.car_centre, g_push.car_frame), float2(pixel) + 0.5, float2(size), float2(g_push.bounds_min.w, g_push.bounds_max.w), g_push.lens.xy, t);
}

void AddWave(uint word, bool condition)
{
    const uint count = WaveActiveCountBits(condition);
    if (count != 0u && WaveIsFirstLane())
    {
        uint ignored;
        g_stats.InterlockedAdd(word * 4u, count, ignored);
    }
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint2 size = uint2(g_push.slots.y, g_push.slots.z);
    if (any(id.xy >= size))
    {
        return;
    }
    const uint flags = g_push.slots.w;
#if CITY_RT_SIGMA
    if ((flags & kFlagSigmaClear) != 0u)
    {
        if (all(id.xy == 0u))
        {
            g_stats.Store(kStatSigmaTrace * 4u, 0u);
            g_stats.Store(kStatSigmaOverBound * 4u, 0u);
        }
        return;
    }
    if (all(id.xy == 0u)) { uint ignored; g_stats.InterlockedOr(kStatSigmaTrace * 4u, 2u, ignored); }
#endif
    const float raw = LoadDepth(int2(id.xy));
    const bool vehicle = (asuint(raw) & 1u) != 0u;
    const float t = asfloat(asuint(raw) & ~1u);
    const bool sky = !(t > 0.0) || t >= kSky * 0.5;
    float car_g = 1.0;
    if ((flags & kFlagCarImage) != 0u)
    {
        car_g = g_textures[BindlessTexture2DIndex(g_push.noise.w)].Load(int3(int2(id.xy), 0)).y;
    }
    const bool distance_view = (flags & kFlagDistanceView) != 0u;
    float4 result = float4(1.0, distance_view ? 0.0 : car_g, 0.0, 1.0);

#if !CITY_RT_SIGMA
    if ((flags & kFlagCheck) != 0u)
    {
        const bool looked = !sky && !vehicle;
        CheckResult c;
        c.kind = 0u;
        c.error = 0.0;
        c.lod = false;
        if (looked)
        {
            c = CheckPixel(id.xy, size, t);
        }
        AddWave(kStatPixels, looked);
        AddWave(kStatHit, looked && c.kind >= 1u && c.kind <= 3u);
        AddWave(kStatWithin1, looked && c.kind == 2u);
        AddWave(kStatWithin5, looked && (c.kind == 2u || c.kind == 3u));
        AddWave(kStatNoHit, looked && c.kind == 4u);
        AddWave(kStatLod, looked && c.kind <= 3u && c.kind >= 1u && c.lod);
        AddWave(kStatHi, looked && c.kind <= 3u && c.kind >= 1u && !c.lod);
        if (looked && c.kind <= 3u && c.kind >= 1u)
        {
            const uint bin = min(uint(c.error / kHistogramStep), kHistogramBins - 1u);
            uint ignored;
            g_stats.InterlockedAdd((kStatHistogram + bin) * 4u, 1u, ignored);
        }
        if ((flags & kFlagView) != 0u && looked)
        {
            result = float4(1.0, c.kind == 2u ? 1.0 : (c.kind == 3u ? 0.5 : 0.0), 1.0, 1.0);
        }
        g_output[id.xy] = result;
        return;
    }
#endif

    if (!sky && (!vehicle || (flags & kFlagVehicleReceivers) != 0u) && t < g_push.lens.w && !(vehicle && SeenThroughPane(id.xy, size, t)))
    {
        const float3 p = ViewPos(float2(id.xy) + 0.5, float2(size), t);
        bool own_car = false;
        if ((flags & kFlagDentSkip) != 0u && vehicle)
        {
            const PaneFrame box = PaneFrameFromWords(g_push.car_centre, g_push.car_frame);
            own_car = all(abs(PaneToCar(box, p)) <= box.half_size + kPaneBoxPad);
        }
        const uint ray_mask = DentSunMask((flags & kFlagDentSkip) != 0u, own_car,
                                          CabinCitySunMask(flags, asuint(raw), g_push.noise.y, CAR_RT_MASK_BODY | CAR_RT_MASK_TYRES),
                                          CAR_RT_MASK_BODY | CAR_RT_MASK_TYRES);
        const float4 traced = TraceSun(id.xy, size, t, p, car_g, ray_mask);
        result = float4(1.0, distance_view ? traced.y : min(traced.y, car_g), traced.z, traced.w);
    }
#if CITY_RT_SIGMA
    else g_distance[id.xy] = 0.0;
#endif
    g_output[id.xy] = result;
}
