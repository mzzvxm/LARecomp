#ifndef RFX_CLOUDS_HLSL
#define RFX_CLOUDS_HLSL

// ============================================================================
// RealityFX Volumetric Clouds Engine - GTA V Legacy (DirectX 11)
// Marched by the add-on's own cloud passes (shaders/rfx_cloud_*.hlsl); the
// water reflection hosts only read the panorama those passes build.
// ============================================================================

// (shader_injection.h provided by clouds_common.hlsli)

// ----------------------------------------------------------------------------
// Native Sky System Telemetry Override
// When compiled into ps_sky_* shaders, map directly to b12 constant registers
// ----------------------------------------------------------------------------
#if defined(RFX_RDR1_ENGINE)
        // Telemetry macros are provided directly by clouds_common.hlsli.
#elif defined(NATIVE_SKY_SYSTEM)
    #undef GAME_SKY_TELEMETRY_AVAILABLE
    #undef GAME_SKY_SUN_DIRECTION
    #undef GAME_SKY_SUN_POSITION
    #undef GAME_SKY_SUN_COLOR_HDR
    #undef GAME_SKY_SUN_COLOR_SDR
    #undef GAME_SKY_MOON_DIRECTION
    #undef GAME_SKY_MOON_POSITION
    #undef GAME_SKY_MOON_COLOR
    #undef GAME_SKY_MOON_INTENSITY
    #undef GAME_SKY_AZIMUTH_EAST
    #undef GAME_SKY_AZIMUTH_WEST
    #undef GAME_SKY_AZIMUTH_TRANS
    #undef GAME_SKY_ZENITH_COLOR
    #undef GAME_SKY_PLANE_COLOR
    #undef GAME_SKY_PLANE_PARAMS
    #undef GAME_SKY_CLOUD_MID_COLOR
    #undef GAME_SKY_CLOUD_SHADOW_COLOR
    #undef GAME_SKY_STARFIELD_INTENSITY

    #define GAME_SKY_TELEMETRY_AVAILABLE 1.0f
    #define GAME_SKY_SUN_DIRECTION       sunDirection
    #define GAME_SKY_SUN_POSITION        sunPosition
    #define GAME_SKY_SUN_COLOR_HDR       sunColorHdr
    #define GAME_SKY_SUN_COLOR_SDR       sunColor
    #define GAME_SKY_MOON_DIRECTION      moonDirection
    #define GAME_SKY_MOON_POSITION       moonPosition
    #define GAME_SKY_MOON_COLOR          moonColor
    #define GAME_SKY_MOON_INTENSITY      moonIntensity
    #define GAME_SKY_AZIMUTH_EAST        azimuthEastColor
    #define GAME_SKY_AZIMUTH_WEST        azimuthWestColor
    #define GAME_SKY_AZIMUTH_TRANS       azimuthTransitionColor
    #define GAME_SKY_ZENITH_COLOR        zenithColor
    #define GAME_SKY_PLANE_COLOR         skyPlaneColor
    #define GAME_SKY_PLANE_PARAMS        skyPlaneParams
    #define GAME_SKY_CLOUD_MID_COLOR     cloudMidColour
    #define GAME_SKY_CLOUD_SHADOW_COLOR  cloudShadowMinusBaseColourTimesShadowStrength
    #define GAME_SKY_STARFIELD_INTENSITY starfieldIntensity
#endif

// ----------------------------------------------------------------------------
// Texture2D Registrations (loaded via RealityFX Addon DDS loader)
// ----------------------------------------------------------------------------
#ifndef RFX_CLOUD_TEXTURES_DECLARED
#define RFX_CLOUD_TEXTURES_DECLARED
Texture2D<float4> NoiseTexture2D      : register(t100);
// 64x64x64 volumes, not slice atlases. The hardware filters and wraps along
// all three axes in one fetch, which is what the manual 8-load path was doing
// by hand, seam handling included.
Texture3D<float4> WorleyBubblyVolume   : register(t101);
Texture3D<float4> WorleySwirleyVolume  : register(t102);

// Supplied by the addon, not borrowed from the host shader: trilinear and
// wrapping on every axis. A clamp sampler would smear the volume at each tile
// boundary instead of repeating it.
SamplerState RFX_WrapSampler : register(s8);

// The game's whole-map terrain height (import_heightmap.py): BC4, 2.5 m cells
// over the world bounds below, height / 1000 m. Row 0 is the south edge.
// Unbound when the file is missing, and then reads as no terrain. The bounds
// and scale are the converter's OUT bounds and HEIGHT_SCALE: change together.
Texture2D<float> RfxTerrainHeightTex : register(t125);
static const float4 RFX_TERRAIN_BOUNDS = float4(-4050.0f, -4050.0f, 5100.0f, 8400.0f);  // min x, min y, max x, max y
static const float  RFX_TERRAIN_SCALE  = 1000.0f;
static float2 s_rfx_terrain_dim = -1.0f;

// Ground height under a GTA world x, y, or -1e6 with no height map.
float rfx_terrain_height(float2 xy)
{
    if (s_rfx_terrain_dim.x < 0.0f) {
        uint w, h;
        RfxTerrainHeightTex.GetDimensions(w, h);
        s_rfx_terrain_dim = float2(w, h);
    }
    if (s_rfx_terrain_dim.x < 1.0f) return -1.0e6f;
    float2 t = (xy - RFX_TERRAIN_BOUNDS.xy) / (RFX_TERRAIN_BOUNDS.zw - RFX_TERRAIN_BOUNDS.xy);
    if (any(t < 0.0f) || any(t > 1.0f)) return -1.0e6f;  // open sea
    float2 uv = clamp(t, 0.5f / s_rfx_terrain_dim, 1.0f - 0.5f / s_rfx_terrain_dim);
    return RfxTerrainHeightTex.SampleLevel(RFX_WrapSampler, uv, 0.0f) * RFX_TERRAIN_SCALE;
}
Texture2D<float4> CurlNoiseTexture     : register(t105);

// The imported Worley volume and cloud type atlas, for the L1 layer (see rfx_l1_layer).
Texture2D<float4> CloudTypeAtlas    : register(t104);
Texture3D<float4> CloudWorleyVolume : register(t109);
#endif

// ----------------------------------------------------------------------------
// Sampler Binding Helper
// In sky system shaders, starFieldSampler_s (s5) or perlinSampler_s (s3) is native.
// In composite shaders, PostFxSampler2_s is native.
// ----------------------------------------------------------------------------
#if !defined(RFX_CLOUD_SAMPLER)
  #if defined(PostFxSampler2_s)
    #define RFX_CLOUD_SAMPLER PostFxSampler2_s
  #elif defined(starFieldSampler_s)
    #define RFX_CLOUD_SAMPLER starFieldSampler_s
  #elif defined(perlinSampler_s)
    #define RFX_CLOUD_SAMPLER perlinSampler_s
  #else
    SamplerState RFX_CLOUD_SAMPLER : register(s5);
  #endif
#endif

// ----------------------------------------------------------------------------
// Constants & Math
// ----------------------------------------------------------------------------
static const float planet_radius = 6371000.0f;
static const float RFX_PI = 3.14159265358979323846f;
static const float isotropic_phase = 0.25f / RFX_PI;

#define CLOUDS_CUMULUS_SIZE 1.0f
#define CLOUDS_CUMULUS_WIND_SPEED 25.0f
// The band this layer occupies. The end distance was 500000 here, ten times
// the reference value, which pushed peak density out to 265 km where a tower
// subtends under three degrees and can only read as a smear along the horizon.

struct LayerParameters
{
    float wind_speed;
    float height_offset;
    float wind_evolution;

    float2 l0_coverage; 
    float l0_cumulus_stratus_blend;
    float l0_extinction_coeff; 
    float l0_thickness;
    float cumulus_altitude;
    float l0_ext; float l0_amb; float l0_abs; float l0_lum; float l0_sun; float l0_sky;
    float l0_moon;
    
    float2 l1_coverage;
    // L1's cloud shape, per weather: cloud type, wispiness, lump scale and
    // lumpiness, skirt/waist/head width multipliers.
    float l1_type;
    float l1_wisps;
    float2 l1_lump;
    float3 l1_band;
    float l1_thickness;
    float altocumulus_altitude;
    float l1_ext; float l1_amb; float l1_abs; float l1_lum; float l1_sun; float l1_sky;
    float l1_moon;

    float saturation;
    float aerial_perspective;
};

struct RealityFXCloudsResult {
    float3 accumulated_light;
    float transmittance;
    float apparent_distance;
    float sun_visibility;
    float moon_visibility;
    float top_fraction;
};


// ----------------------------------------------------------------------------
// Mathematical Utility Functions
// ----------------------------------------------------------------------------
float sqr(float x) { return x * x; }
float2 sqr(float2 v) { return v * v; }
float3 sqr(float3 v) { return v * v; }
float dampen(float x) {
    x = saturate(x);
    return x * (2.0f - x);
}

float lift(float x, float amount) {
    return (x + x * amount) / max(1.0f + x * amount, 1e-5f);
}

float cubic_smooth(float x) {
    return sqr(x) * (3.0f - 2.0f * x);
}

float fmod_hlsl(float x, float y) {
    return x - y * floor(x / y);
}

// ----------------------------------------------------------------------------
// Geometry Intersections (Spherical and Cylindrical in Y-Up Frame)
// ----------------------------------------------------------------------------
// Ray against a sphere concentric with the planet, expressed in altitudes rather
// than radii.
//
// The textbook form, b*b - dot(O,O) + R*R, cannot be used at this scale. Both
// middle terms sit near 4e13, where a float32 ULP is about 4.8 million, while the
// difference they are meant to produce is 2*R*dh: only 12.7 million when the
// camera is a metre from the shell. Evaluated directly at 849 m against an 850 m
// shell it returns +12582912 where the true value is -12743699 — the wrong sign,
// and quantised in 4.8 million steps besides. As the ray angle sweeps, the entry
// distance then jumps between those steps and the layer breaks into concentric
// rings of interference.
//
// Factoring r0^2 - R^2 into (r0 - R)(r0 + R) fixes it, because the first factor
// is just the altitude difference and is exact, and the second is a well
// conditioned sum. Nothing subtracts two enormous numbers any more.
float2 rfx_intersect_altitude_sphere(float cam_height, float3 ray_dir, float sphere_alt) {
    float r0 = cam_height + planet_radius;
    float b  = r0 * ray_dir.y;   // the origin is (0, r0, 0), so the dot reduces to this
    float d2 = (cam_height - sphere_alt) * (cam_height + sphere_alt + 2.0f * planet_radius);
    float discriminant = b * b - d2;
    if (discriminant < 0.0f) return float2(-1.0f, -1.0f);
    float sd = sqrt(discriminant);

    // Stable quadratic roots.
    //
    // Writing them as -b +/- sd is fine on paper and useless here. Near the shell
    // both terms are about 6.4 million while the root itself is the metre or two
    // between the camera and the surface, and the sqrt alone carries a ULP of
    // 0.76 at that magnitude. The subtraction therefore returns the near root
    // with up to 17% error, and the error changes with ray direction, which is
    // what scatters the layer into per-pixel noise.
    //
    // So form the far root first, where the two terms add instead of cancelling,
    // and recover the near one from the fact that the roots multiply to d2.
    float q  = -(b + (b >= 0.0f ? sd : -sd));
    float t0 = q;
    float t1 = (abs(q) > 1e-20f) ? (d2 / q) : q;
    return float2(min(t0, t1), max(t0, t1));
}


// Same logic as before, but the inside/outside tests compare altitudes instead of
// radii. Comparing 6371849 against 6371850 asks float32 to resolve one part in
// six million; comparing 849 against 850 is exact.
float2 rfx_intersect_altitude_shell(float cam_height, float3 ray_dir, float inner_alt, float outer_alt, out float2 gap) {
    gap = float2(-1.0f, -1.0f);
    float2 inner_dists = rfx_intersect_altitude_sphere(cam_height, ray_dir, inner_alt);
    float2 outer_dists = rfx_intersect_altitude_sphere(cam_height, ray_dir, outer_alt);
    float2 dists = float2(-1.0f, -1.0f);
    if (cam_height < inner_alt) {
        if (outer_dists.y >= 0.0f) {
            dists.x = inner_dists.y > 0.0f ? inner_dists.y : outer_dists.x;
            dists.y = outer_dists.y;
        }
    } else if (cam_height > outer_alt) {
        if (outer_dists.y >= 0.0f) {
            // Above the deck, looking out. The ray enters the top at
            // outer_dists.x, leaves through the base at inner_dists.x, passes
            // under the deck, re-enters at inner_dists.y and leaves the top at
            // outer_dists.y.
            //
            // Stopping at the first base crossing threw the second segment away,
            // and toward the horizon that segment is most of the deck. The
            // branch below already solved this for a camera inside the shell:
            // march to the far top crossing and report the dip as a gap the
            // caller can skip. Same geometry, same treatment.
            dists.x = outer_dists.x;
            dists.y = outer_dists.y;
            if (inner_dists.x > 0.0f && inner_dists.y > inner_dists.x) {
                gap = float2(inner_dists.x, inner_dists.y);
            }
        }
    } else {
        // Inside the shell. The march starts at the camera and runs to where the
        // ray leaves through the top.
        //
        // It used to stop at the first crossing of the inner sphere instead,
        // which is wrong because a shell is not convex for a ray that dips below
        // the base and curves back up. From one centimetre inside the base, a ray
        // a thousandth of a radian below horizontal leaves the deck after ten
        // metres and re-enters it twelve kilometres later; clamping to the first
        // crossing threw that second segment away and marched the ten metres.
        // Two centimetres lower the camera takes the branch above, which marches
        // the whole deck, so crossing the base sliced the underside of the cloud
        // off along a line about half a degree wide.
        //
        // The dip is reported as a gap rather than marched. Striding it works but
        // spends the step budget on empty air: at one centimetre inside the base
        // the gap is twelve kilometres long, so the cloud past it was sampled far
        // more coarsely than the same cloud two centimetres lower, and the deck
        // thinned the instant the camera crossed. The caller skips the gap and
        // budgets steps for the cloud on either side of it.
        //
        // A ray that leaves through the base and never returns reports no gap and
        // is bounded by the Earth-occlusion clamp in intersect_curved_shell and by
        // the terrain distance.
        dists.x = 0.0f;
        dists.y = outer_dists.y > 0.0f ? outer_dists.y : 1e7f;
        if (inner_dists.x > 0.0f && inner_dists.y > inner_dists.x) {
            gap = float2(inner_dists.x, inner_dists.y);
        }
    }
    return dists;
}

// Overload for callers that only need the span. The shell is convex for them, or
// the gap does not matter: the sun-occlusion probe is six coarse steps and the
// min-altitude test only asks whether the shell is reachable at all.
float2 rfx_intersect_altitude_shell(float cam_height, float3 ray_dir, float inner_alt, float outer_alt) {
    float2 ignored;
    return rfx_intersect_altitude_shell(cam_height, ray_dir, inner_alt, outer_alt, ignored);
}

// ----------------------------------------------------------------------------
// Localized Planetary Curvature & Cartesian Altitude Mapping
// In the simulation coordinate frame: p.y is altitude, p.xz is horizontal.
// Physical Earth planetary radius: 6,371,000 meters.
// ----------------------------------------------------------------------------
float linear_step(float edge0, float edge1, float x) {
    return saturate((x - edge0) / max(edge1 - edge0, 1e-5f));
}

float curved_planet_altitude(float3 p, float3 cam_pos) {
    float3 from_center = float3(p.x - cam_pos.x, p.y + planet_radius, p.z - cam_pos.z);
    return length(from_center) - planet_radius;
}

float2 intersect_curved_shell(float cam_height, float3 ray_dir, float layer_alt, float layer_thick, out float2 gap) {
#if defined(RFX_RDR1_ENGINE)
    // Never let downward rays from below the cloud base curve around the spherical
    // Earth past the -250m canyon floor and draw clouds over distant water/lakes.
    if (cam_height < layer_alt && ray_dir.y <= 0.0f) {
        gap = float2(-1.0f, -1.0f);
        return float2(-1.0f, -1.0f);
    }
#endif
    float2 dists = rfx_intersect_altitude_shell(cam_height, ray_dir, layer_alt, layer_alt + layer_thick, gap);
    if (dists.y < 0.0f) return dists;

    // Physical Earth occlusion: a ray pointing down into the planet meets the solid ground.
    // RDR1's New Austin and Mexico canyons sit below Y=0, so place the occlusion floor at -250m.
#if defined(RFX_RDR1_ENGINE)
    static const float rfx_earth_floor = -250.0f;
#else
    static const float rfx_earth_floor = 0.0f;
#endif
    if (cam_height >= rfx_earth_floor) {
        float2 earth_dists = rfx_intersect_altitude_sphere(cam_height, ray_dir, rfx_earth_floor);
        if (earth_dists.x > 0.0f) {
            dists.y = min(dists.y, earth_dists.x);
            if (dists.x >= earth_dists.x) return float2(-1.0f, -1.0f);
        }
    }
    return dists;
}

float2 intersect_curved_shell(float cam_height, float3 ray_dir, float layer_alt, float layer_thick) {
    float2 ignored;
    return intersect_curved_shell(cam_height, ray_dir, layer_alt, layer_thick, ignored);
}

// ----------------------------------------------------------------------------
// Phase & Scattering Functions
// ----------------------------------------------------------------------------
float henyey_greenstein_phase(float nu, float g) {
    float gg = g * g;
    return (isotropic_phase - isotropic_phase * gg) / max(pow(max(0.001f, 1.0f + gg - 2.0f * g * nu), 1.5f), 1e-4f);
}


// ----------------------------------------------------------------------------
// Texture Samplers with Hardware-Independent Seamless Wrapping
// ----------------------------------------------------------------------------
// The quintic fade is applied to the coordinate rather than to the fetched
// values, so the texture unit's own bilinear filter performs the interpolation.
// Pushing the coordinate to i + quintic(f) + 0.5 makes the hardware blend with
// exactly the weight the manual version computed, which is the same C2 curve:
// still no interpolation cells, still identical at texel centres, so tuned cloud
// shapes keep their placement.
//
// This replaces four scalar Loads, two address masks and three vector lerps with
// one filtered fetch. Coverage calls it twice, and a dense march step evaluates
// coverage three times over (the step itself plus the sun and moon probes), so
// it is the most-executed function in the shader by a wide margin.
//
// Wrapping moves to the sampler, which is what RFX_WrapSampler is for. The old
// comment claimed the manual "& 511" was needed to avoid seams; that was about
// coordinate magnitude, not the sampler, and the callers now wrap the wind term
// per octave before it ever arrives here.
//
// One caveat worth knowing: D3D11 guarantees only 8 bits of sub-texel precision
// on filter weights, where the manual lerp had full float. The blend is
// therefore quantized to 1/256 between texels. That is far below anything
// visible in a coverage field whose texels are 977 m apart, but it is the one
// respect in which this is not bit-identical.
float4 sample_noise_2d(float2 uv) {
    float2 tex_coord = uv * 512.0f - 0.5f;
    float2 i = floor(tex_coord);
    float2 f = tex_coord - i;

    f = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);

    return SampleNoise2D(CloudU4(kO_noise_slots0).x, (i + f + 0.5f) * (1.0f / 512.0f));
}

float4 sample_bubbly(float3 coord) {
    // frac keeps the coordinate small before it reaches the sampler. World
    // positions run to six figures, and handing those straight to hardware wrap
    // spends all the mantissa on the integer part.
    //
    // The half-texel on z restores the old slice alignment. Hardware filtering
    // applies -0.5 texels on every axis; the manual path applied it on x and y
    // but indexed slices directly, so without this the noise volume reads half a
    // slice out of step with every shape tuned against it.
    float3 c = frac(coord);
    c.z += 0.5f / 64.0f;
    return SampleVolume64Atlas(CloudU4(kO_noise_slots0).w, c);
}

float4 sample_swirley(float3 coord) {
    // frac keeps the coordinate small before it reaches the sampler. World
    // positions run to six figures, and handing those straight to hardware wrap
    // spends all the mantissa on the integer part.
    //
    // The half-texel on z restores the old slice alignment. Hardware filtering
    // applies -0.5 texels on every axis; the manual path applied it on x and y
    // but indexed slices directly, so without this the noise volume reads half a
    // slice out of step with every shape tuned against it.
    float3 c = frac(coord);
    c.z += 0.5f / 64.0f;
    return SampleVolume64Atlas(CloudU4(kO_noise_slots1).x, c);
}

// ----------------------------------------------------------------------------
// Curl noise volume, 32x1024: 32 slices of 32x32 in a single column. Same
// scheme as the Worley atlases, one column instead of eight. Stored biased into
// [0,1], so it decodes back to a signed vector.
// Curl is divergence-free, which is why it shears cloud edges into wisps
// instead of just displacing them the way plain noise would.
// ----------------------------------------------------------------------------
float3 sample_curl_3d(float3 coord) {
    float2 coord_xy = frac(coord.xy);
    // Indices wrapped inside the 32x32 cell rather than insetting it, so the
    // field tiles continuously instead of seaming at every integer of coord.xy.
    float2 tc = coord_xy * 32.0f - 0.5f;
    int2 i0 = (int2)floor(tc);
    float2 f = tc - (float2)i0;
    int2 i1 = (i0 + 1) & 31;
    i0 = i0 & 31;

    float slice = frac(coord.z) * 32.0f;
    float slice0 = floor(slice);
    float slice1 = fmod_hlsl(slice0 + 1.0f, 32.0f);
    float fz = slice - slice0;

    int y0 = (int)slice0 * 32;
    int y1 = (int)slice1 * 32;

    float3 a00 = g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).y)].Load(int3(i0.x, y0 + i0.y, 0)).xyz;
    float3 a10 = g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).y)].Load(int3(i1.x, y0 + i0.y, 0)).xyz;
    float3 a01 = g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).y)].Load(int3(i0.x, y0 + i1.y, 0)).xyz;
    float3 a11 = g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).y)].Load(int3(i1.x, y0 + i1.y, 0)).xyz;
    float3 s0 = lerp(lerp(a00, a10, f.x), lerp(a01, a11, f.x), f.y);

    float3 b00 = g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).y)].Load(int3(i0.x, y1 + i0.y, 0)).xyz;
    float3 b10 = g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).y)].Load(int3(i1.x, y1 + i0.y, 0)).xyz;
    float3 b01 = g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).y)].Load(int3(i0.x, y1 + i1.y, 0)).xyz;
    float3 b11 = g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).y)].Load(int3(i1.x, y1 + i1.y, 0)).xyz;
    float3 s1 = lerp(lerp(b00, b10, f.x), lerp(b01, b11, f.x), f.y);

    return lerp(s0, s1, fz) * 2.0f - 1.0f;
}

RealityFXCloudsResult get_realityfx_clouds_not_hit() {
    RealityFXCloudsResult res;
    res.accumulated_light = 0.0f;
    res.transmittance = 1.0f;
    res.apparent_distance = 1e7f;
    res.sun_visibility = 1.0f;
    res.moon_visibility = 1.0f;
    res.top_fraction = 0.0f;
    return res;
}

RealityFXCloudsResult blend_layers(RealityFXCloudsResult old_res, RealityFXCloudsResult new_res) {
    bool new_in_front = new_res.apparent_distance < old_res.apparent_distance;
    float3 light_behind           = new_in_front ? old_res.accumulated_light : new_res.accumulated_light;
    float3 light_in_front         = new_in_front ? new_res.accumulated_light : old_res.accumulated_light;
    float transmittance_in_front  = new_in_front ? new_res.transmittance : old_res.transmittance;
    
    RealityFXCloudsResult res;
    res.accumulated_light = light_in_front + transmittance_in_front * light_behind;
    res.transmittance = old_res.transmittance * new_res.transmittance;
    float o_front = 1.0f - transmittance_in_front;
    float o_back = (1.0f - (new_in_front ? old_res.transmittance : new_res.transmittance)) * transmittance_in_front;
    float d_front = new_in_front ? new_res.apparent_distance : old_res.apparent_distance;
    float d_back = new_in_front ? old_res.apparent_distance : new_res.apparent_distance;
    float o_sum = o_front + o_back;
    res.apparent_distance = (o_sum > 1e-5f && d_back < 1e6f)
                          ? (d_front * o_front + d_back * o_back) / o_sum
                          : min(old_res.apparent_distance, new_res.apparent_distance);
    float sv_front = new_in_front ? new_res.sun_visibility : old_res.sun_visibility;
    float sv_back = new_in_front ? old_res.sun_visibility : new_res.sun_visibility;
    float tf_front = new_in_front ? new_res.top_fraction : old_res.top_fraction;
    float tf_back = new_in_front ? old_res.top_fraction : new_res.top_fraction;
    res.sun_visibility = (o_sum > 1e-5f) ? (sv_front * o_front + sv_back * o_back) / o_sum : 1.0f;
    float mv_front = new_in_front ? new_res.moon_visibility : old_res.moon_visibility;
    float mv_back = new_in_front ? old_res.moon_visibility : new_res.moon_visibility;
    res.moon_visibility = (o_sum > 1e-5f) ? (mv_front * o_front + mv_back * o_back) / o_sum : 1.0f;
    res.top_fraction = (o_sum > 1e-5f) ? (tf_front * o_front + tf_back * o_back) / o_sum : 0.0f;
    return res;
}

static float s_rfx_sun_visibility = 1.0f;
static float s_rfx_moon_visibility = 1.0f;
static float s_rfx_top_fraction = 0.0f;
static float s_rfx_cam_above = 0.0f;
static float s_rfx_sun_power = 0.5f;
static float s_rfx_moon_power = 0.35f;
static float s_rfx_sky_power = 0.5f;
static float s_rfx_amb_power = 0.5f;
static float s_rfx_lum_power = 1.0f;

// ----------------------------------------------------------------------------
// Cloud Layer 0: Cumulus
// ----------------------------------------------------------------------------
// Wind evolution.
//
// Every tap in the engine used one shared wind offset, so the whole noise field
// translated as a rigid sheet: the cloudscape scrolled past without a single
// cell ever forming or breaking up. Real cloud moves and changes at once.
//
// Giving an octave its own drift is what buys that. Where two octaves align a
// cell thickens; as they slide out of alignment it thins and splits. Nothing is
// sampled twice, so the churn is free.
// ----------------------------------------------------------------------------
static float s_cloud_evolution = 0.0f;
#if defined(RFX_RDR1_ENGINE)
static float s_cloud_evolution_phase = 0.0f;
static float g_l1_weather_weights[6];
#endif
static float s_cloud_saturation = 1.0f;
static float s_cloud_aerial_perspective = 1.0f;
// Sky colour behind the clouds before the stock 2-D cloud layers were added,
// written by the ps_sky_normal_* hosts. Aerial perspective fades distant
// volumetric clouds toward this instead of the finished pixel; the finished
// pixel carries the 2-D cirrus, which then showed through the cumulus.
static float3 s_rfx_clear_sky = 0.0f;
// Density-weighted distance to the cloud the last RenderSkyVolumetricClouds
// call drew, in metres; 1e7 when it drew none. The half-resolution pass writes
// it out beside the colour: the resolve reprojects with it and the fog host
// tests terrain against it.
static float s_rfx_cloud_dist = 1e7f;
// Which side of a cloud the sun lights, by its elevation. s_rfx_light_top is 1
// with the sun 15 degrees or more up (light enters through the top) and falls
// to 0 at the horizon; s_rfx_light_below rises from 0 at the horizon to 1 at
// about 6 degrees under it (light enters through the base). Both 0 means level
// light: the whole flank facing the sun is lit, top to base. The defaults are
// the plain top-lit model, for passes that never set them.
static float s_rfx_light_top = 1.0f;
static float s_rfx_light_below = 0.0f;
// The same for the moon, which is gated off below the horizon: 1 with the moon
// 15 degrees or more up, 0 (level light, flanks lit top to base) at the horizon.
static float s_rfx_moon_top = 1.0f;

// Height inside the layer measured from the side the sun lights, 0.5 when the
// light is level. Shared by the column depth and the phase lift.
float rfx_sun_lit_alt(float alt_frac)
{
    return 0.5f + (alt_frac - 0.5f) * (s_rfx_light_top - s_rfx_light_below);
}

float rfx_moon_lit_alt(float alt_frac)
{
    return 0.5f + (alt_frac - 0.5f) * s_rfx_moon_top;
}

// Low sun brightness limit (Cloud_LowSunMax). The timecycle's sun row is
// sky_sun_col^2 x sky_sun_hdr, and many files carry their largest values at the
// dawn and dusk columns, where the sun is hidden and the row only drives the
// sky's glow: 2-4x noon at 05:00, and 3x noon at 20:00 in overcast. The clouds
// took that as light and came out brighter than at midday. Real light from a
// low sun crosses tens of air masses. The cap is luminance only, so the
// author's hue stays; it halves every 10 degrees under the horizon and doubles
// every 10 above, leaving the sky well above the day's values by mid-morning.
float3 rfx_low_sun_cap(float3 sun, float sun_y)
{
#if defined(CLOUD_LOW_SUN_MAX)
    float at_horizon = CLOUD_LOW_SUN_MAX;
#else
    float at_horizon = 4.0f;
#endif
    if (at_horizon <= 0.0f) return sun;
    float elev_deg = degrees(asin(clamp(sun_y, -1.0f, 1.0f)));
    float cap = at_horizon * exp2(min(elev_deg, 60.0f) / 10.0f);
    float l = dot(max(sun, 0.0f), float3(0.2126f, 0.7152f, 0.0722f));
    return (l > cap) ? sun * (cap / l) : sun;
}

// The column model takes the light path through the layer as its vertical depth
// over sin(elevation). That holds while the path leaves through the top or the
// base; with the sun low it leaves through the side first, and 1/sin ran to 10x
// at 5 degrees and 1000x at the horizon, which left only the tops lit before
// sunset and blacked out clouds at moonrise. The sideways path is the light
// probe's job, so the slant is held at 4x (14.5 degrees).
float rfx_slant(float rcp_light_y)
{
    return min(rcp_light_y, 4.0f);
}
static float  s_rfx_clear_sky_set = 0.0f;
// Cloud_DebugView readbacks.
static float  s_dbg_tw = -1.0f;
// Twilight glow weight: how bright the sky behind the cloud is against the
// cloud's own ambient. A dark dawn sky (overcast) should not light a glowing cloud.
static float  s_rfx_glow_w = 1.0f;
static float3 s_dbg_amb = 0.0f;

float rfx_cloud_evolution()
{
    return max(s_cloud_evolution, 0.0f);
}

float rfx_cloud_evolution_phase(float legacy_phase)
{
#if defined(RFX_RDR1_ENGINE)
    return s_cloud_evolution_phase;
#else
    return legacy_phase * rfx_cloud_evolution();
#endif
}

// Sample a field so that it changes rather than merely moves.
//
// Sliding one octave past another only scrolls faster: translation can never
// make a cell appear or vanish, because every value still exists, just
// somewhere else. Reading from a different region over time and crossfading
// between them can, because then a cell genuinely has no successor.
//
// The phase varies smoothly across space. A single global phase puts the whole
// sky at the same point of the crossfade and reads as breathing; a hash over
// floor(p) gives every cell its own phase but draws the cell grid across the
// clouds as hard slices. Two incommensurate waves avoid both.
// Warp the sampling domain instead of translating or swapping it.
//
// Two earlier attempts sit behind this one. Drifting one octave faster than
// another only scrolls faster, because translation moves every value without
// changing any of them. Crossfading to a different region of the field does
// change them, but discontinuously: cloud dissolves and unrelated cloud fades
// in, which reads as the sky breathing rather than weather.
//
// Displacing the coordinate is what deforms. Neighbouring points move by
// slightly different amounts, so a cell stretches, thins, pinches in the middle
// and separates, and two cells drifting together merge. The field is continuous
// in space and time, so there is no seam and no pulse, and it is built from
// four sine terms rather than a texture fetch, which matters because the march
// is fetch-bound.
//
// Scale is the whole thing here. A noise texel is 1/512 of a coordinate unit
// and a blob spans roughly ten to forty of them, so features are about 0.02 to
// 0.08 units across. A warp much longer than that displaces every point of a
// feature by nearly the same amount, which is translation wearing a different
// name; much shorter and it tears the feature apart instead of bending it.
// These wavelengths land near 0.11 and 0.20 units, a small multiple of a
// feature, and the amplitudes stay under a quarter of the shorter wavelength so
// the displacement never folds the domain back over itself.
//
// The four frequencies are mutually incommensurate on purpose: shared factors
// would beat against each other and lay a repeating pattern over the sky.
float2 rfx_domain_warp(float2 p, float t)
{
    float2 w;
    w.x = sin(p.y * 31.0f + t * 0.90f) + 0.5f * sin(p.y * 57.0f - t * 1.70f);
    w.y = cos(p.x * 29.0f - t * 1.10f) + 0.5f * cos(p.x * 61.0f + t * 1.30f);
    return w * 0.5f;
}

// Coordinate for an octave that should evolve. Returns `p` untouched when the
// control is at zero, so the default path is exactly what it was.
float2 rfx_evolved_coord(float2 p, float t, float amount)
{
    float evo = rfx_cloud_evolution();
    if (evo < 0.001f) return p;
    // Two things scale with the control: how fast the field churns, and how far
    // it is pushed. The distance is capped at a quarter of the shortest warp
    // wavelength, because beyond that the displacement folds the domain back
    // over itself, features cross, and the result tears instead of bending.
    // Turning the control up past that point keeps accelerating the churn
    // without ever reaching the fold.
    float amp = min(amount * evo, 0.025f);
    return p + rfx_domain_warp(p, rfx_cloud_evolution_phase(t)) * amp;
}

// Callers pass a clean world position and the live wind offset. They must not
// pre-add the two: wind displacement grows without bound, metres per second for
// as long as the session runs, and once it passes about four million the float32
// ULP at that magnitude exceeds half a metre. Adding a world position into a
// number that large quantizes the position, and cloud detail snaps to a grid.
// Scaling each term to its octave first keeps both operands small.
//
// The wind term is then wrapped per octave. sample_noise_2d wraps its lookup at
// integer coordinates, so dropping whole periods off the wind offset returns the
// identical texel while holding the coordinate within a couple of units, where
// float32 has precision to spare, instead of letting it climb forever.
//
// The warp phase evolves separately from the sampling offset in RDR1 so a
// heading change can steer an existing cloud without rewinding its evolution.
// The macro octave alone. Its frequency of 2e-6 per metre puts one period at
// 500 km, so it is effectively constant across any short displacement: the
// directional light probes offset by 110 to 140 m, which is 0.03% of a period.
// They can therefore reuse the value the march step already fetched instead of
// re-reading a number that has not changed, which is one filtered fetch saved
// per probe per lit step.
float clouds_cumulus_macro_noise(float2 pos, float2 w_macro, float evo_time) {
    float f_macro = 0.000002f / CLOUDS_CUMULUS_SIZE;
    return sample_noise_2d(rfx_evolved_coord(f_macro * pos + frac(f_macro * w_macro),
                                             evo_time, 0.016f)).x;
}

// Coverage given an already-fetched macro value. The shape octave is still
// sampled at the real position: its period is 37 km, so it does vary across a
// probe offset, and it is the octave that decides where edges fall. Dropping it
// would flatten the directional variation the probe exists to measure.
float clouds_cumulus_coverage_from_macro(float2 pos, float2 w_macro, float evo_time,
                                         LayerParameters params, float macro_n) {
    float f_shape = 0.000027f / CLOUDS_CUMULUS_SIZE;
    float2 noise = float2(
        macro_n,
        sample_noise_2d(rfx_evolved_coord(f_shape * pos + frac(f_shape * w_macro),
                                          evo_time, 0.030f)).w
    );
    float coverage_cu = 0.0f, coverage_st = 0.0f;
    if (params.l0_cumulus_stratus_blend < 0.999f) {
        coverage_cu = lerp(params.l0_coverage.x, params.l0_coverage.y, noise.x);
        coverage_cu = linear_step(sqr(1.0f - coverage_cu), 1.0f, noise.y);
    }
    if (params.l0_cumulus_stratus_blend > 0.001f) {
        coverage_st = cubic_smooth(linear_step(0.9f - params.l0_coverage.x, 1.0f, 2.0f * noise.x * params.l0_coverage.y));
        coverage_st = 0.5f * coverage_st + 1.0f * coverage_st * linear_step(0.3f, 0.6f, noise.y);
        coverage_st = coverage_st / (coverage_st + 1.0f);
    }
    return lerp(coverage_cu, coverage_st, params.l0_cumulus_stratus_blend);
}

// Full evaluation, both octaves. Unchanged in behaviour for every caller that
// has no macro value to hand.
float clouds_cumulus_local_coverage(float2 pos, float2 wind_offset, LayerParameters params) {
    float2 w_macro = wind_offset * CLOUDS_CUMULUS_WIND_SPEED;
    float evo_time = wind_offset.x;
    return clouds_cumulus_coverage_from_macro(pos, w_macro, evo_time, params,
                                              clouds_cumulus_macro_noise(pos, w_macro, evo_time));
}

// How much a deck behaves like ground fog rather than a cumulus deck. Reaches 1
// at 350 m and 0 at 450 m; both the condensation ramp and the base density floor
// read it, so the two stay in step.
float rfx_low_deck_weight(float cumulus_altitude) {
    return smoothstep(450.0f, 350.0f, cumulus_altitude);
}

float clouds_cumulus_altitude_shaping(float density, float altitude_fraction, LayerParameters params) {
    if (params.l0_cumulus_stratus_blend > 0.001f) {
        density = lerp(density, saturate(density * dampen(saturate(2.0f * altitude_fraction) * linear_step(0.0f, 0.1f, altitude_fraction) * linear_step(0.0f, 0.6f, 1.0f - altitude_fraction))), params.l0_cumulus_stratus_blend);
    }
    // Caps the crown over the top 18% without hollowing the core. A deeper
    // subtractive carve in place of this cap was tried and rejected: it ate the
    // thin bright tips that make a cumulus read as lit.
    float top_rounding = smoothstep(1.0f, 0.82f, altitude_fraction);
    density *= top_rounding;
    // Gentle upper taper, enough to avoid flat vertical cylinders while leaving
    // the summits dense.
    density -= smoothstep(0.06f, 0.95f, altitude_fraction) * (0.25f - 0.12f * params.l0_cumulus_stratus_blend);
    // Flat condensation base (LCL). A deck sitting near the ground is meant to
    // read as fog and wrap the terrain, so its base is left solid; a normal deck
    // gets a sharp 1.5% condensation transition rather than a hollowed-out 55 m.
    //
    // This used to branch at exactly 400 m, which meant dragging the altitude
    // slider through that value changed the shape of the base in one step. The
    // two forms are blended across a band instead, so the slider is continuous.
    float low_deck = rfx_low_deck_weight(params.cumulus_altitude);
    density *= lerp(smoothstep(0.0f, 0.015f, altitude_fraction), 1.0f, low_deck);
    return max(0.0f, density);
}

// ----------------------------------------------------------------------------
// L1: L0's cumulus, reshaped by a cloud-type atlas.
//
// L1 is drawn by the same march as L0 (draw_cumulus_clouds with l1 set): the
// same coverage, Worley detail, curl, probes and lighting, on L1's own layer
// and knobs (rfx_l1_layer). Two things change:
//
//   lumps     the imported Worley volume (smooth B channel, 3 km tile,
//             half that vertically) scales the coverage, so cells rise
//             unevenly instead of as one plateau.
//   profile   in place of L0's altitude shaping, a type threshold: at height
//             h there is cloud where the lumped coverage clears 1 - G(h) of
//             the type's atlas column; the density is how far it clears it,
//             rescaled to 0..1 like L0's coverage, times B. L0's detail,
//             curl, lift and probes then work on it unchanged. The default
//             type (0.20) is wide at the base, pinched in the middle and wide
//             again near the top: anvils. Only
//             the strongest cells reach the narrow middle, so most stay low
//             skirts and the strong ones grow anvils.
//
// The cost over L0 is that one tap and two atlas Loads per step. L1's cells
// read the coverage noise at an offset, so they do not sit over L0's. Without
// the textures L1 is L0's shape on L1's layer.
// ----------------------------------------------------------------------------
static const float  L1_LUMP_TILE   = 3000.0f;    // m per tile, lumps
static const float  L1_LUMP        = 0.6f;       // how much the lumps scale the coverage
static const float2 L1_OFFSET      = float2(37013.0f, -21011.0f); // m, L1's coverage against L0's

static int   g_l1_col   = 26;
static float g_l1_gmax  = 1.0f;
static float g_l1_base  = 0.15f;  // atlas height of the type's lowest cloud
static float g_l1_top   = 0.95f;  // and of its highest
static float3 g_l1_band = float3(1.0f, 1.0f, 1.0f);
#if defined(RFX_RDR1_ENGINE)
// One entry for each distinct atlas column in the active weather mix.
static float4 g_l1_profiles[6]; // column, weight, base, top
static uint g_l1_profile_count;
#endif

// Atlas and Worley volume must both be loaded: column 6 at half height has
// A > 0 in the real atlas, and no Worley texel is zero in all four channels.
bool rfx_l1_active()
{
    return g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).z)].Load(int3(6, 64, 0)).a > 0.0f
        && dot(g_textures_3d[BindlessTexture3DIndex(CloudU4(kO_noise_slots1).y)].Load(int4(0, 0, 0, 0)), 1.0f) > 0.0f;
}

int rfx_l1_column(float type)
{
    return clamp(int(saturate(type) * 128.0f), 0, 127);
}

float rfx_l1_lump_scale(LayerParameters params) { return max(params.l1_lump.x, 0.05f); }
float rfx_l1_lumpiness(LayerParameters params)  { return max(params.l1_lump.y, 0.0f); }
float rfx_l1_wispiness(LayerParameters params)  { return max(params.l1_wisps, 0.0f); }

// Once per pixel: the type's column; the atlas heights of its lowest and
// highest cloud, which the layer is stretched over; and a bound on its width
// (largest G times the largest band multiplier), under which no height can
// have cloud, so the march gate can skip it.
float rfx_l1_profile_bounds(int column, out float base, out float top)
{
    float gmax = 0.0f;
    float lo = 1.0f, hi = 0.0f;
    [loop]
    for (int row = 0; row < 128; row += 4)
    {
        float g = g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).z)].Load(int3(column, row, 0)).g;
        gmax = max(gmax, g);
        if (g > 0.02f)
        {
            float h = 1.0f - float(row) * (1.0f / 127.0f);
            lo = min(lo, h);
            hi = max(hi, h);
        }
    }
    // The rows in between can rise a little above the ones read, and the
    // span's ends lie up to one step past the rows that found it.
    base = max(lo - 4.0f / 127.0f, 0.0f);
    top  = min(hi + 4.0f / 127.0f, 1.0f);
    if (top <= base + 0.05f) { base = 0.0f; top = 1.0f; }
    return gmax + 0.04f;
}

void rfx_l1_setup(LayerParameters params)
{
    g_l1_band = max(params.l1_band, 0.0f);
    float max_band = max(g_l1_band.x, max(g_l1_band.y, g_l1_band.z));
#if defined(RFX_RDR1_ENGINE)
    const float types[6] = {CLOUD_W_RDR_CLEAR_L1_TYPE, CLOUD_W_RDR_FAIR_L1_TYPE, CLOUD_W_RDR_CLOUDY_L1_TYPE,
                            CLOUD_W_RDR_RAINY_L1_TYPE, CLOUD_W_RDR_STORMY_L1_TYPE, CLOUD_W_RDR_SNOWY_L1_TYPE};
    g_l1_profile_count = 0u;
    float total = 0.0f;
    [loop] for (uint p = 0u; p < 6u; ++p) {
        float weight = g_l1_weather_weights[p];
        if (weight <= 0.0f) continue;
        int col = rfx_l1_column(types[p]);
        uint j = 0u;
        [loop] for (; j < g_l1_profile_count; ++j) {
            if (int(g_l1_profiles[j].x) == col) break;
        }
        if (j == g_l1_profile_count) {
            g_l1_profiles[j] = float4(col, 0.0f, 0.0f, 1.0f);
            ++g_l1_profile_count;
        }
        g_l1_profiles[j].y += weight;
        total += weight;
    }

    if (g_l1_profile_count > 1u) {
        float bound = 0.0f;
        [loop] for (uint j = 0u; j < g_l1_profile_count; ++j) {
            float4 profile = g_l1_profiles[j];
            profile.y /= total;
            bound += profile.y * rfx_l1_profile_bounds(int(profile.x), profile.z, profile.w);
            g_l1_profiles[j] = profile;
        }
        g_l1_gmax = min(bound * max_band, 1.0f);
        return;
    }
    g_l1_col = g_l1_profile_count == 1u ? int(g_l1_profiles[0].x) : rfx_l1_column(params.l1_type);
#else
    g_l1_col = rfx_l1_column(params.l1_type);
#endif
    g_l1_gmax = min(rfx_l1_profile_bounds(g_l1_col, g_l1_base, g_l1_top) * max_band, 1.0f);
}

// The type's profile at height h of the layer (0 base, 1 top). Columns are
// separate types and must never be filtered together, so this interpolates
// two point reads in height only.
float4 rfx_l1_profile(int col, float h)
{
    float row = (1.0f - saturate(h)) * 127.0f;
    int r0 = int(floor(row));
    int r1 = min(r0 + 1, 127);
    return lerp(g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).z)].Load(int3(col, r0, 0)),
                g_textures[BindlessTexture2DIndex(CloudU4(kO_noise_slots0).z)].Load(int3(col, r1, 0)), row - float(r0));
}

// L1's coverage. L0's formula puts its cut at (1 - c)^2, which suits L0's
// coverage range but not L1's: at ExtraSunny's 0.435 the cut is 0.32, while
// the shape noise never drops below about 0.4 (p5 0.40, median 0.53, p95
// 0.68). Every texel got some coverage, mostly about 0.3, so the anvil type
// only ever filled its wide base band: one continuous flat sheet. This cut is
// set against the noise's real range instead (c 0.435 leaves about 45% of the
// sky with cloud, c 0.15 a few percent), and ramps to full over 0.22 above
// it, so only the strongest cells reach the anvil's neck and head.
static const float L1_CUT       = 0.70f;
static const float L1_CUT_SLOPE = 0.35f;
static const float L1_CUT_RAMP  = 0.22f;

float rfx_l1_coverage_from_macro(float2 pos, float2 w_macro, float evo_time,
                                 LayerParameters params, float macro_n)
{
    float f_shape = 0.000027f / CLOUDS_CUMULUS_SIZE;
    float n = sample_noise_2d(rfx_evolved_coord(f_shape * pos + frac(f_shape * w_macro),
                                                evo_time, 0.030f)).w;
    float c = lerp(params.l0_coverage.x, params.l0_coverage.y, macro_n);
    // At c = 0 the cut (0.70) still lets the noise's top few percent through,
    // so a fading layer kept a scatter of skirts right up to the 0.01 gate that
    // stops drawing it, then lost them in one frame. This takes them to zero
    // by c = 0.05.
    return saturate((n - (L1_CUT - L1_CUT_SLOPE * c)) * (1.0f / L1_CUT_RAMP)) * saturate(c * 20.0f);
}

// The type threshold: at height h there is cloud where the coverage v clears
// 1 - G(h). The density is how far it clears it, rescaled to 0..1, not a step.
// L0's density ramps up from each cloud's edge, and its detail erosion is
// weighted by dampen(1 - density), so it carves the thin edges and leaves the
// core. A step (smoothstep over 0.12) put almost every
// sample at full density: nothing for the Worley octaves and curl to carve,
// and a uniformly dense, flat-lit blob.
//
// h is the height in the layer. The type's own span, lowest to highest cloud,
// is stretched over the whole layer, so L1's clouds sit in it the way L0's
// sit in theirs: base at 0, where L0's base shaping and lighting expect it.
// Read in place, the anvil type has no cloud in its bottom 15%, so every L1
// cloud started on one plane partway up the layer, which L0's height-graded
// lighting coloured as a mid-cloud slice.
// Split in two so the caller can test the threshold before paying for the
// lump tap: the lumps only lower the coverage, so a coverage that does not
// clear t0 at this height cannot clear it lumped. Returns (t0, B).
float2 rfx_l1_type_threshold(float h)
{
    float2 prof;
#if defined(RFX_RDR1_ENGINE)
    // Sample each selected type in its own height span before crossfading.
    // Interpolating column indices would visit unrelated cloud shapes.
    if (g_l1_profile_count > 1u) {
        prof = 0.0f;
        [loop] for (uint j = 0u; j < g_l1_profile_count; ++j) {
            float4 profile = g_l1_profiles[j];
            prof += profile.y * rfx_l1_profile(int(profile.x), lerp(profile.z, profile.w, saturate(h))).gb;
        }
    } else
#endif
    {
        prof = rfx_l1_profile(g_l1_col, lerp(g_l1_base, g_l1_top, saturate(h))).gb;
    }
    float w_skirt = 1.0f - smoothstep(0.15f, 0.45f, h);
    float w_head  = smoothstep(0.55f, 0.85f, h);
    float band = dot(g_l1_band, float3(w_skirt, 1.0f - w_skirt - w_head, w_head));
    return float2(1.0f - saturate(prof.x * band), prof.y);
}

float rfx_l1_type_density(float2 thr, float v)
{
    return saturate((v - thr.x) / max(1.0f - thr.x, 0.05f)) * thr.y;
}

// The lumps: the Worley volume's smooth B channel (p5..p95 0.37..0.77),
// stretched to 0..1.
float rfx_l1_lump(float3 pos, float3 wind3, LayerParameters params)
{
    float f = rfx_l1_lump_scale(params) / L1_LUMP_TILE;
    float3 u = float3(pos.x, pos.y * 2.0f, pos.z) * f + frac(wind3 * f);
    float b = SampleVolume64Atlas(CloudU4(kO_noise_slots1).y, frac(u)).b;
    return saturate((b - 0.3f) * 2.0f);
}

// L1's layer and knobs in the slots L0's march reads. The extinction
// coefficient stays the weather's L0 one, so L1 Light Extinction means what
// L0 Light Extinction does.
LayerParameters rfx_l1_layer(LayerParameters params)
{
    LayerParameters q = params;
    q.l0_coverage = params.l1_coverage;
    q.l0_cumulus_stratus_blend = 0.0f;
    q.l0_thickness = params.l1_thickness;
    q.cumulus_altitude = params.altocumulus_altitude;
    q.l0_ext = params.l1_ext;   q.l0_amb = params.l1_amb; q.l0_abs = params.l1_abs;
    q.l0_lum = params.l1_lum;   q.l0_sun = params.l1_sun; q.l0_sky = params.l1_sky;
    q.l0_moon = params.l1_moon;
    return q;
}

// The 2D footprint the occlusion estimate reads for L1.
// l1_tex: rfx_l1_active(), read once by the caller rather than per sample.
float clouds_altocumulus_local_coverage(float2 pos, float2 wind_offset, LayerParameters params, bool l1_tex) {
    LayerParameters q = rfx_l1_layer(params);
    pos += L1_OFFSET;
    if (!l1_tex)
        return clouds_cumulus_local_coverage(pos, wind_offset, q);
    float2 w_macro = wind_offset * CLOUDS_CUMULUS_WIND_SPEED;
    float evo_time = wind_offset.x;
    return rfx_l1_coverage_from_macro(pos, w_macro, evo_time, q, clouds_cumulus_macro_noise(pos, w_macro, evo_time));
}

// `coverage` is the value the caller already computed for its own early-out.
// Passing it in rather than recomputing saves two texture reads per march step
// for a number that is guaranteed identical: same position, same wind, same
// parameters.
// l1: shape by the cloud type profile instead of L0's altitude shaping.
float clouds_cumulus_density(float3 pos, float curved_alt, float2 wind_offset, LayerParameters params, float dist_s, float coverage, bool l1) {
    float cumulus_bottom = params.cumulus_altitude;
    float cumulus_top = cumulus_bottom + params.l0_thickness;
    if (curved_alt < cumulus_bottom || curved_alt > cumulus_top) return 0.0f;

    // Wind kept as a displacement vector rather than a position already moved by
    // it, so every sampling site below can scale it to its own octave and wrap it
    // there instead of carrying an ever-growing sum.
    float3 wind3 = float3(wind_offset.x, 0.0f, wind_offset.y) * CLOUDS_CUMULUS_WIND_SPEED;
    float altitude_fraction = (curved_alt - cumulus_bottom) / max(params.l0_thickness, 1.0f);
    float density;
    if (l1) {
        float2 thr = rfx_l1_type_threshold(altitude_fraction);
        if (coverage <= thr.x) return 0.0f;
        // The light march reads the lumps too. With their mean (0.55) the
        // light crossed a smooth shape, and the same in every pixel; it cost
        // no measurable time to read them.
        float lump = rfx_l1_lump(pos, wind3, params);
        float v = coverage * lerp(1.0f, lump, saturate(L1_LUMP * rfx_l1_lumpiness(params)));
        density = rfx_l1_type_density(thr, v);
    } else {
        density = clouds_cumulus_altitude_shaping(coverage, altitude_fraction, params);
    }
    if (density < 1e-6f) return 0.0f;

    float detail_weight = smoothstep(80000.0f, 60000.0f, dist_s);
    if (detail_weight > 0.0f) {
#ifdef CLOUD_DETAIL_SCALE
        float detail_freq_scale = CLOUD_DETAIL_SCALE;
#else
        float detail_freq_scale = 1.0f;
#endif
        float3 curl_offset = float3(0.0f, 0.0f, 0.0f);
        float curl_k = 0.0f;
#if defined(CLOUD_CURL_STRENGTH)
        curl_k = CLOUD_CURL_STRENGTH;
#endif
        // L1's wisps: extra curl on top of the global strength, which reaches
        // down to the base at half strength instead of stopping there.
        float wisps = l1 ? rfx_l1_wispiness(params) : 0.0f;
        if (curl_k + wisps > 0.001f) {
            // Rises through the layer: cloud tops shear, the condensation base does not.
            float rise = saturate(altitude_fraction * 1.4f);
            if (l1) rise = lerp(0.5f, 1.0f, rise);
            float shear = (curl_k + 2.0f * wisps) * 120.0f * rise;
            curl_offset = sample_curl_3d(pos * 0.00035f + frac(wind3 * 0.00035f)) * shear;
        }
        // The fine octave carries roughly 200 m features. Past about 35 km one of
        // those spans under six pixels at a normal field of view, so it stops
        // reading as shape and starts contributing aliasing instead, and the
        // fetch that produced it is wasted. The coarse octave is left alone: at
        // 1.1 km its features still cover around twenty pixels at the far end of
        // the march.
        //
        // detail_weight cannot do this job either. It ramps between 60 and 80 km,
        // which a grazing ray does reach — the 55 km cap is on the span of the
        // traversal, not on distance from the camera, and the entry point alone
        // is tens of km out near the horizon. But it governs both octaves
        // together, and the coarse one is still worth carrying out there.
        float fine_weight = smoothstep(55000.0f, 35000.0f, dist_s);
        // Walking the volume's third axis over time re-cuts the billows from a
        // different slice of the noise, so they boil in place instead of holding
        // one frozen shape while they travel.
        float3 evo_slice = float3(0.0f, 0.0f, rfx_cloud_evolution_phase(wind_offset.x) * 0.35f);
        float f0 = 0.0009f * detail_freq_scale;
        float worley_0 = sample_bubbly((pos + curl_offset) * f0 + frac(1.2f * wind3 * f0) + evo_slice).x;
        float f1 = 0.005f * detail_freq_scale;
        float worley_1 = (fine_weight > 0.001f)
                       ? sample_swirley((pos + curl_offset * 1.6f) * f1 + frac(1.4f * wind3 * f1) + evo_slice * 1.7f).x
                       : 0.0f;
        float detail_fade = 0.20f * smoothstep(0.85f, 1.0f, 1.0f - altitude_fraction) - 0.35f * smoothstep(0.05f, 0.5f, altitude_fraction) + 0.6f;
        density -= detail_weight * (0.33f * sqr(worley_0) * dampen(saturate(1.0f - density)));
        // The fine octave works only where the cloud is thin, so deepening it
        // for L1's wisps frays the edges and leaves the core.
        density -= detail_weight * fine_weight * (0.40f * (1.0f + wisps) * sqr(worley_1) * dampen(saturate(1.0f - density)) * detail_fade);
    }
    density = lift(max(0.0f, density), lerp(3.0f, 12.0f, altitude_fraction));
    // Hold 50% density at the base so it reads dark and solid for a normal deck,
    // and full density right to the base for a low one. Same blend as the
    // condensation ramp above, and for the same reason: it was a hard branch at
    // 400 m, so the base density jumped as the slider crossed it.
    float base_floor = lerp(0.50f + 0.50f * smoothstep(0.02f, 0.20f, altitude_fraction),
                            1.0f, rfx_low_deck_weight(params.cumulus_altitude));
    density *= base_floor;

    // Terrain contact. pos is the cloud frame (y up), so the GTA ground under
    // it is at world x = pos.x, y = pos.z. Cloud thins out over the last
    // stretch above the ground instead of passing into it, and gathers a
    // little just above that, so a deck below a ridge reads as pushed against
    // it. The height map is a coarse grid of each cell's highest point, so
    // the margin is generous on purpose.
#if defined(CLOUD_TERRAIN_CONTACT)
    if (CLOUD_TERRAIN_CONTACT > 0.001f && density > 0.0f) {
        float ground = rfx_terrain_height(pos.xz);
        if (ground > -1.0e5f) {
            float margin = 120.0f * CLOUD_TERRAIN_CONTACT;
            float above = pos.y - ground;
            float keep = smoothstep(0.0f, margin, above);
            float gather = keep * (1.0f - smoothstep(margin, 3.0f * margin, above));
            density *= keep * (1.0f + 0.6f * min(CLOUD_TERRAIN_CONTACT, 1.0f) * gather);
        }
    }
#endif
    return density;
}

// ============================================================================
// AAA Physically-Based Volumetric Cloud Lighting Engine
// ============================================================================
struct CloudLightingResult {
    float3 in_scattering;
    float step_trans;
};

// ----------------------------------------------------------------------------
// Engine fog colour, mirrored from lighting_globals (b3 in the fog pass).
// The sky program does not bind that buffer, so the addon captures it by size
// and republishes the c43-c59 window into the injection buffer. A timecycle can
// build its whole night sky out of fog rather than the sky dome, and in that
// case the dome colours read near-black while the fog rows hold the real
// colour. Returns false when the mirror has not been populated yet.
// ----------------------------------------------------------------------------
// Window base is float 452 = element 113 = lighting_globals c50.
#define RFX_FOG_TELEMETRY_FLAG   injectedSettingsBuffer[112].w    // float 451
#define RFX_FOG_COLOR_DAY        injectedSettingsBuffer[118].xyz  // c55 globalFogColor
#define RFX_FOG_COLOR_EAST       injectedSettingsBuffer[119].xyz  // c56 globalFogColorE
#define RFX_FOG_COLOR_MOON       injectedSettingsBuffer[121].xyz  // c58 globalFogColorMoon

// ------------------------------------------------------------
// 1:1 GTA V Native Atmospheric Sky Dome Color Function
// Evaluates the exact mathematical sky gradient from b12 cbuffers
// ------------------------------------------------------------
float3 get_native_sky_color(float3 viewDir)
{
#if defined(RFX_RDR1_ENGINE)
    return rfx_rdr1_sky_color(viewDir);
#elif defined(GAME_SKY_TELEMETRY_AVAILABLE)
    if (GAME_SKY_TELEMETRY_AVAILABLE > 0.5f) {
        // Convert Cloud Simulation Frame (X=East, Y=Up, Z=North) to GTA V world space (X=East, Y=North, Z=Up)
        float3 gta_dir = float3(viewDir.x, viewDir.z, viewDir.y);

        // Azimuth blend: sqrt(-X * 0.5 + 0.5)
        float azimuthBlend = sqrt(saturate(-gta_dir.x * 0.5f + 0.5f));
        float zenithBlend = saturate(gta_dir.z); // Z is Up in GTA V; clamp to horizon for downward rays

#if defined(RFX_RDR1_ENGINE)
        float3 zenith_ambient = GAME_SKY_ZENITH_COLOR;
#elif defined(NATIVE_SKY_SYSTEM)
        float transPos = azimuthTransitionPosition;
#else
        float transPos = injectedSettingsBuffer[66].w; // c2.w: azimuthTransitionPosition
#endif
        transPos = clamp(transPos, 0.05f, 0.95f);

        float3 eastCol = GAME_SKY_AZIMUTH_EAST;
        float3 westCol = GAME_SKY_AZIMUTH_WEST;
        float3 transCol = GAME_SKY_AZIMUTH_TRANS;

        // Telemetry safety guard: captured colours unpopulated / all zeros.
        //
        // The fallback has to know the time of day. Three summed colour lengths
        // under 0.005 is meant to mean "nothing captured yet", but a real night
        // sky is genuinely that dark, so after sunset this guard fires on valid
        // telemetry. Returning daylight blue then makes every host on this path
        // -- water and geometry, not the sky dome -- fade its cloud into a lit
        // blue while the sky hosts fade theirs into the actual night sky. That is
        // the over-bright cloud over water and terrain after dark.
        if (length(eastCol) + length(westCol) + length(transCol) < 0.005f) {
            bool rfx_night = (GAME_SKY_SUN_DIRECTION.z <= 0.0f);
            return rfx_night ? float3(0.0015f, 0.0025f, 0.0060f) : float3(0.35f, 0.45f, 0.65f);
        }

        float3 azimuthColor = (azimuthBlend < transPos) ?
            lerp(eastCol, transCol, azimuthBlend / transPos) :
            lerp(transCol, westCol, (azimuthBlend - transPos) / (1.0f - transPos));

        float3 zenithCol = GAME_SKY_ZENITH_COLOR;
#if defined(RFX_RDR1_ENGINE)
        float3 zenith_ambient = GAME_SKY_ZENITH_COLOR;
#elif defined(NATIVE_SKY_SYSTEM)
        float3 zenithTransColor = zenithTransitionColor;
        float2 zenithEastWestBlend = zenithConstants.xy;
#else
        float3 zenithTransColor = injectedSettingsBuffer[68].xyz; // c4: zenithTransitionColor
        float2 zenithEastWestBlend = injectedSettingsBuffer[69].xy; // c5: zenithConstants
#endif
        float zEastBlend = zenithEastWestBlend.x > 0.0f ? zenithEastWestBlend.x : 0.5f;
        float zWestBlend = zenithEastWestBlend.y > 0.0f ? zenithEastWestBlend.y : 0.5f;
        float zenithTransBlend = lerp(zEastBlend, zWestBlend, azimuthBlend);
        float3 newZenithTransCol = lerp(azimuthColor, zenithTransColor, saturate(zenithTransBlend));

#if defined(RFX_RDR1_ENGINE)
        float3 zenith_ambient = GAME_SKY_ZENITH_COLOR;
#elif defined(NATIVE_SKY_SYSTEM)
        float rawZenithTransPos = zenithConstants.z;
#else
        float rawZenithTransPos = injectedSettingsBuffer[69].z;
#endif
        float zenithTransPos = rawZenithTransPos > 0.0f ? rawZenithTransPos : 0.25f;
        float bottomToZenith = saturate(zenithBlend / max(zenithTransPos, 0.01f));
        float zenithToTop = saturate((zenithBlend - zenithTransPos) / max(1.0f - zenithTransPos, 0.01f));

        float3 skyCol = (zenithBlend < zenithTransPos) ?
            lerp(azimuthColor, newZenithTransCol, bottomToZenith) :
            lerp(newZenithTransCol, zenithCol, zenithToTop);

        // Returned unscaled. No vanilla GTA V sky permutation reads hdrIntensity,
        // so the sky dome rendered by the game is unscaled by it. Returning skyCol
        // directly ensures 1:1 radiometric parity between sky hosts and geometry/water hosts.
        return skyCol;
    }
#endif
    // Same reasoning as the guard above: a daylight constant is wrong after dark.
    bool rfx_night_fallback = false;
#if defined(GAME_SKY_SUN_DIRECTION)
    rfx_night_fallback = (GAME_SKY_SUN_DIRECTION.z <= 0.0f);
#endif
    return rfx_night_fallback ? float3(0.0015f, 0.0025f, 0.0060f) : float3(0.35f, 0.45f, 0.65f);
}

bool rfx_engine_fog_ambient(float sun_elevation, out float3 fog_ambient)
{
    fog_ambient = float3(0.0f, 0.0f, 0.0f);
#if defined(RFX_RDR1_ENGINE)
    return false;
#else
    if (RFX_FOG_TELEMETRY_FLAG < 0.5f) return false;

    // globalFogColorE is the timecycle's "Far Colour" and carries most of the
    // dawn and dusk hue; globalFogColor is its "Sun Colour" and adds the warm
    // cast near the sun. Weighted toward the far row because that is the one
    // that dominates, with the moon row taking over after dark.
    float3 far_col = RFX_FOG_COLOR_EAST;
    float3 sun_col = RFX_FOG_COLOR_DAY;
    float3 day_fog = (dot(far_col, 1.0f) > 1e-4f) ? lerp(far_col, sun_col, 0.35f)
                                                  : sun_col;
    float3 night_fog = RFX_FOG_COLOR_MOON;
    if (dot(night_fog, 1.0f) < 1e-4f) night_fog = far_col;

    // Twilight, not day/night. The previous blend keyed on night_amount, which
    // stays pinned at 1 until the sun crosses the horizon, so every hour of
    // dawn and dusk still picked the moon row and the clouds carried a night
    // colour through the exact window the far colour was authored for. This
    // band opens well before sunrise, which is when the sky actually turns.
    float twilight = smoothstep(-0.32f, 0.02f, sun_elevation);
    fog_ambient = lerp(night_fog, day_fog, twilight);
    return dot(fog_ambient, 1.0f) > 1e-4f;
#endif
}

CloudLightingResult evaluate_aaa_cloud_lighting(
    float density,
    float alt_frac,
    float step_length,
    float extinction_rate,
    float absorption_rate,
    float layer_thickness,
    float cos_theta_primary,
    float cos_theta_secondary,
    float rcp_light_y,
    float rcp_secondary_y,
    float3 primary_color,
    float3 secondary_color,
    float3 sky_ambient,
    float3 ground_ambient,
    float3 cloud_shadow_tint,
    float sun_power,
    float sky_power,
    float amb_power,
    float lum_power,
    float moon_power,
    float light_od_primary = -1.0f,
    float light_od_secondary = -1.0f)
{
    // light_od_*: the optical depth toward the light actually marched through
    // the cloud (rfx_cloud_light_od, density x metres), or < 0 where it was
    // not marched and the height-column estimate below stands in.

    CloudLightingResult res;
    
    // 1. Beer-Lambert Optical Depth along View Ray:
    float step_od = density * extinction_rate * step_length;
    res.step_trans = exp(-step_od);
#if defined(RFX_CLOUD_TRANSMITTANCE_ONLY)
    res.in_scattering = 0.0f;
    return res;
#endif

    // 2. Physical Height-Gradient Self-Shadowing + Directional Light Probe Occlusion:
    // Height measured from the side the sun lights: the top with the sun high,
    // the whole flank at the horizon, the base once it is under it.
    float sun_alt = rfx_sun_lit_alt(alt_frac);
    float height_depth = density * sqr(max(0.0f, 1.02f - sun_alt)) * layer_thickness * rfx_slant(rcp_light_y);
    // Direct sunlight reaches into the billows on the flanks rather than being
    // extinguished by the whole 1-D vertical column depth.
    height_depth *= lerp(1.0f, 0.35f, saturate(rcp_light_y * 0.5f));
    float sun_depth = height_depth * absorption_rate;
    const bool sun_marched = light_od_primary >= 0.0f;
    if (sun_marched) sun_depth = light_od_primary * absorption_rate;

    // Direct Light Chromatic Sunset Extinction (Phase 2):
    // As sun approaches the horizon, blue wavelengths extinguish rapidly in deep atmosphere and cloud bulk,
    // while warm red and amber wavelengths penetrate further into cloud edges and billows.
    float sun_elevation = saturate(1.0f / max(rcp_light_y, 1.0f));
    float sunset_factor = max(saturate(1.0f - sun_elevation * 3.2f), s_rfx_light_below);
    float3 chromatic_extinction = lerp(float3(1.0f, 1.0f, 1.0f), float3(0.68f, 0.86f, 1.35f), sunset_factor);
    
    // Primary single scattering attenuation with chromatic extinction:
    float3 sun_trans_0 = exp(-sun_depth * chromatic_extinction);
    float sun_trans_lum = dot(sun_trans_0, float3(0.299f, 0.587f, 0.114f));

    // 3. Unreal Engine Multi-Scattering Approximation Octaves Cascade:
    // Models multi-bounce photon transport in thick participating media (albedo ≈ 1.0).
    // Octave 0: Base single scattering (crisp forward peak / silver lining)
    // Octave 1: First multiple bounce (softened forward lobe, deeper volume penetration)
    // Octave 2: Deep volume diffusion (isotropic multiple scatter, internal body luminosity)
    static const float ms_attenuation   = 0.50f; // Extinction scaling per octave (UE Multi-Scattering Occlusion)
    static const float ms_contribution  = 0.42f; // Energy contribution ratio per octave (UE Multi-Scattering Contribution)
    static const float ms_eccentricity  = 0.50f; // Forward eccentricity reduction per octave (UE Multi-Scattering Eccentricity)

    float silver_lining_mult = 1.0f;
#ifdef CLOUD_SILVER_LINING
    silver_lining_mult = max(0.0f, CLOUD_SILVER_LINING);
#endif

    // Octave 0 Phase (Single Scatter: Sharp forward silver lining + retro-reflective glory backscatter)
    float hg_close_0 = henyey_greenstein_phase(cos_theta_primary, 0.82f);  // Forward diffraction peak
    float hg_mid_0   = henyey_greenstein_phase(cos_theta_primary, 0.40f);  // Forward transition halo
    float hg_back_0  = henyey_greenstein_phase(cos_theta_primary, -0.38f); // Retro-reflective glory / opposition surge
    float phase_0 = (0.50f * silver_lining_mult) * hg_close_0 + 0.28f * hg_mid_0 + 0.18f * hg_back_0 + 0.04f * isotropic_phase;
    // The height lift stood in for self-shadowing; a marched light has its own.
    if (!sun_marched) phase_0 = lerp(phase_0 * 0.85f, phase_0 * 1.30f, smoothstep(0.08f, 0.92f, sun_alt));
    float3 sun_scat_0 = sun_trans_0 * phase_0;

    // Octave 1 Phase (1st Multiple Bounce: softened forward & backward lobes, 2x deeper penetration)
    float sun_depth_1 = sun_depth * ms_attenuation;
    float3 sun_trans_1 = exp(-sun_depth_1 * chromatic_extinction);
    float hg_close_1 = henyey_greenstein_phase(cos_theta_primary, 0.82f * ms_eccentricity);
    float hg_mid_1   = henyey_greenstein_phase(cos_theta_primary, 0.40f * ms_eccentricity);
    float hg_back_1  = henyey_greenstein_phase(cos_theta_primary, -0.38f * ms_eccentricity);
    float phase_1 = 0.38f * hg_close_1 + 0.32f * hg_mid_1 + 0.18f * hg_back_1 + 0.12f * isotropic_phase;
    float3 sun_scat_1 = sun_trans_1 * phase_1 * ms_contribution;

    // Octave 2 Phase (Deep Volume Multiple Scattering: 4x deeper penetration, near-isotropic diffusion)
    float sun_depth_2 = sun_depth * sqr(ms_attenuation);
    float3 sun_trans_2 = exp(-sun_depth_2 * chromatic_extinction);
    float hg_close_2 = henyey_greenstein_phase(cos_theta_primary, 0.82f * sqr(ms_eccentricity));
    float hg_back_2  = henyey_greenstein_phase(cos_theta_primary, -0.38f * sqr(ms_eccentricity));
    float phase_2 = 0.22f * hg_close_2 + 0.18f * hg_back_2 + 0.60f * isotropic_phase;
    float3 sun_scat_2 = sun_trans_2 * phase_2 * sqr(ms_contribution);

    // 4. Powder sugar boundary effect:
    float powder = 1.0f - exp(-step_od * 3.5f);

    // 5. Direct Sunlight Contribution:
    float3 direct_sun_energy = (sun_scat_0 + sun_scat_1 + sun_scat_2) * powder;
    float sun_mult = max(sun_power * 4.5f, 0.05f);
#ifdef CLOUD_SUN_POWER
    sun_mult *= CLOUD_SUN_POWER;
#endif
    float3 direct_primary = primary_color * direct_sun_energy * sun_mult;

    // 6. Secondary Light (Moon at night with dual-lobe glory backscatter cascade):
    float3 direct_secondary = 0.0f;
    if (dot(secondary_color, 1.0f) > 0.001f) {
        float moon_alt = rfx_moon_lit_alt(alt_frac);
        float moon_depth = density * sqr(max(0.0f, 1.02f - moon_alt)) * layer_thickness * rfx_slant(rcp_secondary_y)
                         * absorption_rate;
        const bool moon_marched = light_od_secondary >= 0.0f;
        if (moon_marched) moon_depth = light_od_secondary * absorption_rate;
        
        // Moon Octave 0
        float moon_trans_0 = exp(-moon_depth);
        float hg_close_m0 = henyey_greenstein_phase(cos_theta_secondary, 0.82f);
        float hg_mid_m0   = henyey_greenstein_phase(cos_theta_secondary, 0.40f);
        float hg_back_m0  = henyey_greenstein_phase(cos_theta_secondary, -0.38f);
        float phase_m0 = 0.50f * hg_close_m0 + 0.28f * hg_mid_m0 + 0.18f * hg_back_m0 + 0.04f * isotropic_phase;
        if (!moon_marched) phase_m0 = lerp(phase_m0 * 0.85f, phase_m0 * 1.30f, smoothstep(0.08f, 0.92f, moon_alt));
        float moon_scat_0 = moon_trans_0 * phase_m0;

        // Moon Octave 1
        float moon_depth_1 = moon_depth * ms_attenuation;
        float moon_trans_1 = exp(-moon_depth_1);
        float hg_close_m1 = henyey_greenstein_phase(cos_theta_secondary, 0.82f * ms_eccentricity);
        float hg_mid_m1   = henyey_greenstein_phase(cos_theta_secondary, 0.40f * ms_eccentricity);
        float hg_back_m1  = henyey_greenstein_phase(cos_theta_secondary, -0.38f * ms_eccentricity);
        float phase_m1 = 0.38f * hg_close_m1 + 0.32f * hg_mid_m1 + 0.18f * hg_back_m1 + 0.12f * isotropic_phase;
        float moon_scat_1 = moon_trans_1 * phase_m1 * ms_contribution;

        // Moon Octave 2
        float moon_depth_2 = moon_depth * sqr(ms_attenuation);
        float moon_trans_2 = exp(-moon_depth_2);
        float hg_close_m2 = henyey_greenstein_phase(cos_theta_secondary, 0.82f * sqr(ms_eccentricity));
        float hg_back_m2  = henyey_greenstein_phase(cos_theta_secondary, -0.38f * sqr(ms_eccentricity));
        float phase_m2 = 0.22f * hg_close_m2 + 0.18f * hg_back_m2 + 0.60f * isotropic_phase;
        float moon_scat_2 = moon_trans_2 * phase_m2 * sqr(ms_contribution);

        // Octave 0 is the single-scatter term and the only one that carries the
        // moon's direction; octaves 1 and 2 are multiple scattering, and octave 2
        // is 60% isotropic while being the least attenuated of the three. Moon
        // power scales moon_color, which lifts all three equally, so turning it
        // up brightened the whole sky instead of the side facing the moon.
        //
        // Holding the multiple-scatter octaves at their unscaled level lets the
        // power raise the directional term alone. At or below 1 nothing changes,
        // so this only alters what was already the unhelpful direction to push.
        // The moon is the only light in the sky at night, so its multiple-scatter
        // octaves set the floor brightness for every cloud at once: octave 2 is
        // 60% isotropic and the least attenuated of the three, which is why
        // distant cloud lifted as hard as the lit side. Holding those octaves
        // well below the single-scatter term keeps the moon's own direction
        // readable and stops it washing the whole sky evenly.
        float ms_moon = 0.45f;
#if defined(CLOUD_MOON_POWER)
        // Above 1 the power raises only the directional term, so pushing it up
        // sharpens toward the moon rather than flooding.
        ms_moon *= 1.0f / max(CLOUD_MOON_POWER, 1.0f);
#endif
        float direct_moon_energy = (moon_scat_0 + (moon_scat_1 + moon_scat_2) * ms_moon) * powder;
        // Its own multiplier, not the sun's. sun_mult carries a 0.05 floor, so a
        // layer whose direct sun was taken to zero still lit its clouds with the
        // moon at night, and the only way to see the ambient was to zero a
        // control labelled for the sun.
        float moon_mult = max(moon_power * 4.5f, 0.05f);
        direct_secondary = secondary_color * direct_moon_energy * moon_mult;
    }

    // 7. Ambient: sky light from above, ground light from below, one gradient
    // up through the layer. Both ends carry the sky's own hue (ground_ambient
    // is built from it), so a base reads darker than a top but not a different
    // colour. Self-shadowing is the light march's job: the height and density
    // AO, Base Darkness, Shadow Depth, the timecycle shadow tint, the
    // fog-colour override and the sun-suppression term all stood in for it,
    // and between them they pulled bases toward other hues at night.
    float amb_mult = max(amb_power * 3.5f, 0.05f) * max(sky_power, 0.1f);
#ifdef CLOUD_SKY_POWER
    amb_mult *= CLOUD_SKY_POWER;
#endif
    float3 ambient = lerp(ground_ambient, sky_ambient * 1.05f, smoothstep(0.0f, 1.0f, alt_frac)) * amb_mult;

    // Desaturate ambient sky light with per-preset saturation control:
    float cloud_sat = s_cloud_saturation;
    float amb_lum = dot(ambient, float3(0.2126f, 0.7152f, 0.0722f));
    ambient = lerp(float3(amb_lum, amb_lum, amb_lum), ambient, saturate(cloud_sat));

    // 8. Energy-Conserving In-Scattering per Voxel:
    float lum_mult = max(lum_power * 3.8f, 0.1f);
    // Twilight glow. Near sunrise and sunset the clouds' own scattering is what
    // carries the sky's colour; raising luminance only inside the twilight band
    // brightens dawn and dusk without flattening the day (Cloud_TwilightGlow).
#if defined(CLOUD_TWILIGHT_GLOW)
    lum_mult *= 1.0f + max(CLOUD_TWILIGHT_GLOW, 0.0f) * saturate(s_dbg_tw) * s_rfx_glow_w;
#else
    lum_mult *= 1.0f + 1.5f * saturate(s_dbg_tw) * s_rfx_glow_w;
#endif
    res.in_scattering = (direct_primary + direct_secondary + ambient) * (1.0f - res.step_trans) * lum_mult;
    return res;
}

// ----------------------------------------------------------------------------
// March step budget
// ----------------------------------------------------------------------------
// The step count used to be fixed by view angle and the step length fell out of
// it, which meant sampling quality swung by a factor of nineteen across the
// screen. Looking straight up, a ray crossed 900 m of deck in 26 steps: 35 m
// each, about right. At two degrees of elevation the same 74-ish steps had to
// span 26 km, so the step reached 347 m and the march took two or three samples
// through the entire cloud. That is what shredded silhouettes near the horizon,
// and no amount of dithering fixes a march that never samples the shape.
//
// So the length is chosen first and the count follows from it. Where that would
// demand more steps than the budget allows the step stretches instead, which
// degrades the same way the old code did but evenly, rather than only in the
// places that were already worst.

// Steps stretch with absolute distance from the camera, not with progress along
// the ray. A cloud 40 km out covers few pixels however the ray reached it, so a
// coarse step there costs little; a cloud overhead needs fine steps even though
// the ray is nearly done. Keying this to march fraction, as an earlier attempt
// did, stretched the steps of a short overhead crossing for no reason.
float rfx_step_growth(float dist)
{
    // Flat out to 6 km, then ramping to 3x by 36 km. Stretching from 2 km
    // to 4x softened cloud a few km out, once the dithered offset spanned
    // the whole step, and cost more than the empty-sky stride below saves.
    return 1.0f + 2.0f * saturate((dist - 6000.0f) * (1.0f / 30000.0f));
}

// The step near the camera, in metres. The count follows from it.
float rfx_step_target() { return 35.0f; }

// Returns the count, and writes the base step that goes with it. The growth
// factor is evaluated once at the midpoint of the span: the count only needs to
// be approximately right, because the loop stops on distance rather than on the
// counter, and the base is then solved so the steps actually cover the span.
// Length of the marched span that can actually hold cloud. The shell is not
// convex for a ray that leaves through the base and curves back into it, and the
// gap between those crossings is empty. Budgeting steps over it is what made the
// deck thin as the camera crossed the base.
float rfx_cloud_span(float near_dist, float march_length, float2 gap) {
    if (gap.y <= gap.x) return march_length;
    float far_dist = near_dist + march_length;
    float lo = clamp(gap.x, near_dist, far_dist);
    float hi = clamp(gap.y, near_dist, far_dist);
    return max(march_length - max(0.0f, hi - lo), 1.0f);
}

float rfx_cloud_mid(float near_dist, float far_dist, float2 gap) {
    if (gap.y <= gap.x) return (near_dist + far_dist) * 0.5f;
    float lo = clamp(gap.x, near_dist, far_dist);
    float hi = clamp(gap.y, near_dist, far_dist);
    float len_near = max(0.0f, lo - near_dist);
    float len_far  = max(0.0f, far_dist - hi);
    float total = len_near + len_far;
    if (total <= 1e-4f) return (near_dist + far_dist) * 0.5f;
    float mid_near = (near_dist + lo) * 0.5f;
    float mid_far  = (hi + far_dist) * 0.5f;
    return (mid_near * len_near + mid_far * len_far) / total;
}

// How far the step budget is stretched on a grazing ray.
static const float RFX_GRAZE_MULTIPLIER = 3.0f;

uint rfx_step_budget(float march_length, float growth_mid, uint max_steps, out float step_base)
{
    float g_mid = rfx_step_growth(growth_mid);
    float target = rfx_step_target();
    uint min_n = (march_length < 4000.0f) ? 16u : 8u;
    uint n = (uint)clamp(march_length / (target * g_mid), (float)min_n, (float)max_steps);
    step_base = march_length / (float(n) * g_mid);
    return n;
}

#if defined(RFX_CLOUD_PASS)
#define RFX_CLOUD_LIGHT_MARCH 1
#endif

#if defined(RFX_CLOUD_LIGHT_MARCH)
// Light march: optical depth (density x metres) from p toward the light
// through the cloud's shape, five steps doubling from 3% of the layer's
// thickness (about 0.9 thicknesses in all), each at a dithered point inside
// its step so the step edges do not print as bands; the temporal resolve
// averages the shift away. The noise detail is left out (as past 80 km,
// clouds_cumulus_density skips it): shadowing
// follows the billows' bulk, which is what reads, and detail in the light
// path cost the most and printed as fine streaks in the shading. Stops where
// the path leaves the layer. Only the add-on's own passes can afford it: the
// game's reflection shaders keep the height-column estimate.
float rfx_cloud_light_od(float3 p, float3 light_dir, float3 camPos, float2 wind_offset,
                         LayerParameters params, float dist_s, bool l1_shape,
                         float2 cov_off, float2 w_macro, float evo_t, float dither)
{
    float bottom = params.cumulus_altitude;
    float top = bottom + params.l0_thickness;
    float st = max(params.l0_thickness, 100.0f) * 0.03f;
    // Half a cycle from the primary march's offset. This ties where the light
    // samples land to where the primary sample landed, and the light march's
    // coarse steps can show as faint level layers in L1. An independent
    // offset removed them but shimmered; see README, "Cloud banding".
    float j = frac(dither + 0.5f);
    float t = 0.0f, od = 0.0f;
    [loop] for (int k = 0; k < 5; ++k) {
        float3 q = p + light_dir * (t + j * st);
        t += st;
        float qa = curved_planet_altitude(q, camPos);
        if (qa < bottom || qa > top) break;
        float mn = clouds_cumulus_macro_noise(q.xz + cov_off, w_macro, evo_t);
        float cov = l1_shape
            ? rfx_l1_coverage_from_macro(q.xz + cov_off, w_macro, evo_t, params, mn)
            : clouds_cumulus_coverage_from_macro(q.xz + cov_off, w_macro, evo_t, params, mn);
        if (cov > 1e-5f) {
            od += clouds_cumulus_density(q, qa, wind_offset, params, 1.0e5f, cov, l1_shape) * st;
        }
        st *= 2.0f;
    }
    return od;
}
#endif

RealityFXCloudsResult draw_cumulus_clouds(
    float3 camPos, float3 ray_dir, float3 sky_base_color,
    float distance_to_terrain, float dither, float2 wind_offset,
    float3 sun_dir, float3 moon_dir,
    float3 sun_color, float3 moon_color, LayerParameters params,
    int samples, float render_distance, bool l1)
{
    // l1: this is the L1 layer (params from rfx_l1_layer), shaped by the
    // cloud type profile when its textures are loaded.
    RealityFXCloudsResult res = get_realityfx_clouds_not_hit();
    if (params.l0_coverage.y < 0.01f) return res;
    float cumulus_bottom = params.cumulus_altitude;
    float cumulus_thickness = params.l0_thickness;
    float2 shell_gap;
    float2 dists = intersect_curved_shell(camPos.y, ray_dir, cumulus_bottom, cumulus_thickness, shell_gap);
    if (dists.y < 0.0f) return res;
    dists.y = min(dists.y, render_distance);
    if (dists.x >= dists.y) return res;
    if (distance_to_terrain >= 0.0f) {
        dists.y = min(dists.y, distance_to_terrain);
        if (dists.x >= dists.y) return res;
    }
    float ray_length = dists.y - dists.x;
    if (ray_length <= 0.0f) return res;
    float gap_len = (shell_gap.y > shell_gap.x) ? (shell_gap.y - shell_gap.x) : 0.0f;
    float march_length = min(ray_length, 55000.0f + gap_len);
    // The horizon budget is raised because grazing rays now need the steps they
    // were always short of. Most of that extra span is empty sky, which the
    // coverage gate below clears at two taps and a double stride, so the cost
    // lands mainly where there is actually cloud to resolve.
    uint max_steps = (uint)lerp((float)samples * RFX_GRAZE_MULTIPLIER, (float)samples * 0.55f, abs(ray_dir.y));
    float step_base;
    float cloud_span = rfx_cloud_span(dists.x, march_length, shell_gap);
    uint primary_steps = rfx_step_budget(cloud_span, rfx_cloud_mid(dists.x, dists.x + march_length, shell_gap),
                                         max_steps, step_base);
    float3 accumulated_light = 0.0f;
    float transmittance = 1.0f;
    float ds = 0.0f; float dws = 0.0f;

    // Dual-light setup: always evaluate BOTH sun and moon contributions
    float cos_theta_sun = dot(ray_dir, sun_dir);
    float cos_theta_moon = dot(ray_dir, moon_dir);
    float rcp_sun_y = 1.0f / (max(abs(sun_dir.y), 0.03f) + 1e-3f);
    float rcp_moon_y = 1.0f / (abs(moon_dir.y) + 1e-3f);
    float3 sky_ambient = sky_base_color * 1.20f;
    float sun_up = saturate(sun_dir.y);
    float3 ground_bounce = sun_color * sun_up * float3(0.18f, 0.22f, 0.24f) * 0.35f;
    float3 ground_ambient = sky_base_color * float3(0.80f, 0.85f, 0.95f) * 0.55f + ground_bounce;

    // Native cloud shadow tint from Rockstar's timecycle (c16)
    float3 cloud_shadow_tint = 0.0f;
#if defined(GAME_SKY_TELEMETRY_AVAILABLE)
    cloud_shadow_tint = GAME_SKY_CLOUD_SHADOW_COLOR;
#endif

    float ext_rate = 0.0028f * (params.l0_ext * params.l0_extinction_coeff / 0.2f);
    float abs_rate = 0.0028f * (params.l0_abs / 0.75f);

    // Unreal Engine Conservative Density Space Skipping:
    // Fast 2D macro coverage check skips empty atmosphere with coarse steps (3x).
    // When cloud volume is detected, it falls back to the full step for the 3D Worley detail and an accurate integration.
    // The start offset spans the whole first step. Steps past 2 km are up to
    // four times step_base, so an offset of step_base alone left most of each
    // step unsampled by any pixel, and the cloud printed as fixed slices.
    float dist_s = dists.x + step_base * rfx_step_growth(dists.x) * dither;
    float last_od_sun = 0.0f, last_od_moon = 0.0f;
    float sv_acc = 0.0f, mv_acc = 0.0f, top_acc = 0.0f;

    // The type setup (32 atlas Loads) waits for the first step with any L1
    // coverage, so rays that cross only empty sky never pay it.
    bool l1_shape = l1 && rfx_l1_active();
    bool l1_ready = false;
    float2 cov_off = l1 ? L1_OFFSET : float2(0.0f, 0.0f);

    [loop]
    for (uint i = 0u; i < primary_steps; ++i) {
        if (dist_s >= dists.y || transmittance < 0.025f) break;
        // The width of this step. It feeds the optical depth as well as the
        // advance: the transmittance integral weights density by the distance
        // actually travelled, so handing the lighting a fixed width while the
        // march takes variable ones would thicken or thin cloud purely with range.
        float step_now = step_base * rfx_step_growth(dist_s);
        float3 p = camPos + ray_dir * dist_s;
        float curved_alt = curved_planet_altitude(p, camPos);
        float alt_frac = saturate((curved_alt - cumulus_bottom) / max(cumulus_thickness, 1.0f));

        // Outside the deck. The density function returns zero here without
        // sampling anything, but the coverage probe below would still pay two
        // filtered fetches to find that out. Curved ray geometry puts a real
        // number of steps out here on grazing rays.
        if (curved_alt < cumulus_bottom || curved_alt > cumulus_bottom + cumulus_thickness) {
            // Skip the sub-base gap in one move rather than striding it. Without
            // this the steps saved by the budget above are spent here instead.
            if (shell_gap.y > shell_gap.x && dist_s >= shell_gap.x && dist_s < shell_gap.y) {
                // Re-entered at the same dithered phase, or every pixel would
                // restart in step and slice the far side of the gap.
                dist_s = shell_gap.y + max(step_now * dither, 0.1f);
            } else {
                dist_s += step_now;
            }
            continue;
        }

        // 1. Cheap 2D Macro Coverage Check:
        float2 w_macro = wind_offset * CLOUDS_CUMULUS_WIND_SPEED;
        float evo_t = wind_offset.x;
        float macro_n = clouds_cumulus_macro_noise(p.xz + cov_off, w_macro, evo_t);
        float conservative_coverage = l1_shape
            ? rfx_l1_coverage_from_macro(p.xz + cov_off, w_macro, evo_t, params, macro_n)
            : clouds_cumulus_coverage_from_macro(p.xz + cov_off, w_macro, evo_t, params, macro_n);
        if (conservative_coverage < 1e-5f) {
            // Three steps: the coverage test is conservative, so a long
            // stride over sky with no coverage costs nothing visible.
            dist_s += step_now * 3.0f;
            continue;
        }
        if (l1_shape && !l1_ready) { rfx_l1_setup(params); l1_ready = true; }
        // L1's type profile holds no cloud at any height under 1 - (its largest G).
        if (l1_shape && conservative_coverage <= 1.0f - g_l1_gmax) {
            dist_s += step_now * 2.0f;
            continue;
        }

        // 2. Full 3D Density & Worley Detail Sampling:
        float density = clouds_cumulus_density(p, curved_alt, wind_offset, params, dist_s,
                                               conservative_coverage, l1_shape);
        if (density < 1e-6f) {
            // Full stride only. This point is inside the coverage footprint, so
            // there is cloud material nearby even though the 3D detail carved it
            // away here, and striding past an edge quantizes the silhouette.
            dist_s += step_now;
            continue;
        }

        // 2b. Directional Single Light Probe:
        // Evaluates light occlusion along the sun vector using 2D macro coverage and vertical height profile
        // (Zero 3D texture reads - eliminates raymarch texture fetch bottleneck)
        // Guarded the way the moon probe below already is. After dusk sun_color
        // is black and every result derived from this probe is multiplied away,
        // so the two filtered fetches and the trace it performs were being spent
        // to compute a zero.
        float od_sun = -1.0f, od_moon = -1.0f;
#if defined(RFX_CLOUD_LIGHT_MARCH)
        // A sample under ~1.5% opacity barely moves the result: it reuses the
        // last marched depths, which stay continuous along the ray.
        {
            // Samples under ~4% opacity reuse the last result. A light under a
            // tenth of the other one is not marched at all (the estimate lights
            // it): at twilight that is the moon against the sun, or the reverse.
            bool march_now = density * ext_rate * step_now > 0.04f;
            float sun_l = dot(sun_color, 1.0f), moon_l = dot(moon_color, 1.0f);
            if (sun_l > 0.001f && sun_l > 0.1f * moon_l) {
                if (march_now) last_od_sun = rfx_cloud_light_od(p, sun_dir, camPos, wind_offset, params,
                                                                dist_s, l1_shape, cov_off, w_macro, evo_t, dither);
                od_sun = last_od_sun;
            }
            if (moon_l > 0.001f && moon_l > 0.1f * sun_l) {
                if (march_now) last_od_moon = rfx_cloud_light_od(p, moon_dir, camPos, wind_offset, params,
                                                                 dist_s, l1_shape, cov_off, w_macro, evo_t, dither);
                od_moon = last_od_moon;
            }
        }
#endif

        // 3. Physically-Based Volumetric In-Scattering:
        // The lighting estimates the cloud above a sample as the rest of the
        // layer (density x (1 - h)^2 x thickness). L0's cells mostly fill
        // their layer; L1's do not: a weak cell is only the type's skirt, and
        // shading it as if an anvil stood on top left skirts dark and only the
        // tall cells' tops sunlit. A cell's height follows its coverage (full
        // height by about 0.6), so the column is scaled by it.
        float light_column = l1_shape ? cumulus_thickness * saturate(conservative_coverage * 1.5f + 0.1f)
                                      : cumulus_thickness;
        CloudLightingResult lres = evaluate_aaa_cloud_lighting(
            density, alt_frac, step_now, ext_rate, abs_rate, light_column,
            cos_theta_sun, cos_theta_moon, rcp_sun_y, rcp_moon_y,
            sun_color, moon_color, sky_ambient, ground_ambient, cloud_shadow_tint,
            params.l0_sun, params.l0_sky, params.l0_amb, params.l0_lum,
            params.l0_moon, od_sun, od_moon);

        accumulated_light += lres.in_scattering * transmittance;
        float weight = (1.0f - lres.step_trans) * transmittance;
        transmittance *= lres.step_trans;
        ds += dist_s * weight; dws += weight;
        {
            float column = density * sqr(max(0.0f, 1.02f - alt_frac)) * light_column;
            float sun_vis = (od_sun >= 0.0f)
                ? exp(-od_sun * abs_rate * 0.45f)
                : exp(-column * min(rcp_sun_y, 3.0f) * abs_rate);
            float moon_vis = (od_moon >= 0.0f)
                ? exp(-od_moon * abs_rate * 0.45f)
                : exp(-column * min(rcp_moon_y, 3.0f) * abs_rate);
            sv_acc += sun_vis * weight;
            mv_acc += moon_vis * weight;
            top_acc += alt_frac * weight;
        }

        dist_s += step_now;
    }




    res.accumulated_light = accumulated_light;
    res.transmittance = transmittance;
    res.apparent_distance = (dws == 0.0f) ? 1e7f : (ds / dws);
    res.sun_visibility = (dws > 0.0f) ? sv_acc / dws : 1.0f;
    res.moon_visibility = (dws > 0.0f) ? mv_acc / dws : 1.0f;
    res.top_fraction = (dws > 0.0f) ? top_acc / dws : 0.0f;
    return res;
}

// ----------------------------------------------------------------------------
// Cloud Layer: Cirrus
// ----------------------------------------------------------------------------





// ----------------------------------------------------------------------------
// Weather Preset Parameter Initializer (Per-Weather Presets)
// ----------------------------------------------------------------------------
LayerParameters get_cloud_weather_preset(int preset_id) {
    LayerParameters p;
    // Default baseline values
    p.wind_speed = 1.0f;
    p.height_offset = 0.0f;
    p.wind_evolution = 0.15f;
    p.l0_thickness = 900.0f;
    p.l1_thickness = 600.0f;
    p.l0_ext = 2.0f; p.l0_amb = 0.75f; p.l0_abs = 0.15f; p.l0_lum = 1.0f; p.l0_sun = 0.20f; p.l0_sky = 0.25f; p.l0_moon = 0.15f;
    p.l1_ext = 2.0f; p.l1_amb = 0.20f; p.l1_abs = 0.75f; p.l1_lum = 0.25f; p.l1_sun = 0.15f; p.l1_sky = 1.0f; p.l1_moon = 0.15f;
    p.l0_coverage = float2(0.20f, 0.40f);
    p.l0_cumulus_stratus_blend = 0.0f;
    p.l0_extinction_coeff = 0.10f;
    p.l1_coverage = float2(0.10f, 0.30f);
    p.l1_type = 0.205f;
    p.l1_wisps = 0.5f;
    p.l1_lump = float2(1.0f, 1.0f);
    p.l1_band = float3(1.0f, 1.0f, 1.0f);
    p.cumulus_altitude = 850.0f;
    p.altocumulus_altitude = 1800.0f;
    p.saturation = 1.0f;
    p.aerial_perspective = 1.0f;

    if (preset_id == 0) { // RDR1 Clear (exact GTA V Legacy ExtraSunny preset)
#if defined(RFX_RDR1_ENGINE)
#ifdef CLOUD_W_RDR_CLEAR_WIND
        p.wind_speed = CLOUD_W_RDR_CLEAR_WIND;
        p.height_offset = CLOUD_W_RDR_CLEAR_HEIGHT;
        p.wind_evolution = CLOUD_W_RDR_CLEAR_EVO;
        p.l0_coverage = float2(CLOUD_W_RDR_CLEAR_L0_COV_MIN, CLOUD_W_RDR_CLEAR_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_RDR_CLEAR_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_RDR_CLEAR_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_RDR_CLEAR_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_RDR_CLEAR_L0_THICKNESS;
        p.l0_ext = CLOUD_W_RDR_CLEAR_L0_EXT;
        p.l0_sun = CLOUD_W_RDR_CLEAR_L0_SUN;
        p.l0_moon = CLOUD_W_RDR_CLEAR_L0_MOON;
        p.l0_sky = CLOUD_W_RDR_CLEAR_L0_SKY;
        p.l0_amb = CLOUD_W_RDR_CLEAR_L0_AMB;
        p.l0_abs = CLOUD_W_RDR_CLEAR_L0_ABS;
        p.l0_lum = CLOUD_W_RDR_CLEAR_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_RDR_CLEAR_L1_COV_MIN, CLOUD_W_RDR_CLEAR_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_RDR_CLEAR_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_RDR_CLEAR_L1_THICKNESS;
        p.l1_ext = CLOUD_W_RDR_CLEAR_L1_EXT;
        p.l1_sun = CLOUD_W_RDR_CLEAR_L1_SUN;
        p.l1_moon = CLOUD_W_RDR_CLEAR_L1_MOON;
        p.l1_sky = CLOUD_W_RDR_CLEAR_L1_SKY;
        p.l1_amb = CLOUD_W_RDR_CLEAR_L1_AMB;
        p.l1_abs = CLOUD_W_RDR_CLEAR_L1_ABS;
        p.l1_lum = CLOUD_W_RDR_CLEAR_L1_LUM;
        p.l1_type = CLOUD_W_RDR_CLEAR_L1_TYPE;
        p.l1_wisps = CLOUD_W_RDR_CLEAR_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_RDR_CLEAR_L1_LUMP_SCALE, CLOUD_W_RDR_CLEAR_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_RDR_CLEAR_L1_SKIRT, CLOUD_W_RDR_CLEAR_L1_WAIST, CLOUD_W_RDR_CLEAR_L1_HEAD);
        p.saturation = CLOUD_W_RDR_CLEAR_SAT;
        p.aerial_perspective = CLOUD_W_RDR_CLEAR_AERIAL;
#endif
        return p;
#endif
#ifdef CLOUD_W_EXTRASUNNY_WIND
        p.wind_speed = CLOUD_W_EXTRASUNNY_WIND;
        p.height_offset = CLOUD_W_EXTRASUNNY_HEIGHT;
        p.wind_evolution = CLOUD_W_EXTRASUNNY_EVO;
        p.l0_coverage = float2(CLOUD_W_EXTRASUNNY_L0_COV_MIN, CLOUD_W_EXTRASUNNY_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_EXTRASUNNY_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_EXTRASUNNY_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_EXTRASUNNY_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_EXTRASUNNY_L0_THICKNESS;
        p.l0_ext = CLOUD_W_EXTRASUNNY_L0_EXT;
        p.l0_sun = CLOUD_W_EXTRASUNNY_L0_SUN;
        p.l0_moon = CLOUD_W_EXTRASUNNY_L0_MOON;
        p.l0_sky = CLOUD_W_EXTRASUNNY_L0_SKY;
        p.l0_amb = CLOUD_W_EXTRASUNNY_L0_AMB;
        p.l0_abs = CLOUD_W_EXTRASUNNY_L0_ABS;
        p.l0_lum = CLOUD_W_EXTRASUNNY_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_EXTRASUNNY_L1_COV_MIN, CLOUD_W_EXTRASUNNY_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_EXTRASUNNY_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_EXTRASUNNY_L1_THICKNESS;
        p.l1_ext = CLOUD_W_EXTRASUNNY_L1_EXT;
        p.l1_sun = CLOUD_W_EXTRASUNNY_L1_SUN;
        p.l1_moon = CLOUD_W_EXTRASUNNY_L1_MOON;
        p.l1_sky = CLOUD_W_EXTRASUNNY_L1_SKY;
        p.l1_amb = CLOUD_W_EXTRASUNNY_L1_AMB;
        p.l1_abs = CLOUD_W_EXTRASUNNY_L1_ABS;
        p.l1_lum = CLOUD_W_EXTRASUNNY_L1_LUM;
        p.l1_type = CLOUD_W_EXTRASUNNY_L1_TYPE;
        p.l1_wisps = CLOUD_W_EXTRASUNNY_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_EXTRASUNNY_L1_LUMP_SCALE, CLOUD_W_EXTRASUNNY_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_EXTRASUNNY_L1_SKIRT, CLOUD_W_EXTRASUNNY_L1_WAIST, CLOUD_W_EXTRASUNNY_L1_HEAD);
#ifdef CLOUD_W_EXTRASUNNY_SAT
        p.saturation = CLOUD_W_EXTRASUNNY_SAT;
        p.aerial_perspective = CLOUD_W_EXTRASUNNY_AERIAL;
#endif
#endif
    }
    else if (preset_id == 1) { // RDR1 Fair (exact GTA V Legacy Clear preset)
#if defined(RFX_RDR1_ENGINE)
#ifdef CLOUD_W_RDR_FAIR_WIND
        p.wind_speed = CLOUD_W_RDR_FAIR_WIND;
        p.height_offset = CLOUD_W_RDR_FAIR_HEIGHT;
        p.wind_evolution = CLOUD_W_RDR_FAIR_EVO;
        p.l0_coverage = float2(CLOUD_W_RDR_FAIR_L0_COV_MIN, CLOUD_W_RDR_FAIR_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_RDR_FAIR_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_RDR_FAIR_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_RDR_FAIR_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_RDR_FAIR_L0_THICKNESS;
        p.l0_ext = CLOUD_W_RDR_FAIR_L0_EXT;
        p.l0_sun = CLOUD_W_RDR_FAIR_L0_SUN;
        p.l0_moon = CLOUD_W_RDR_FAIR_L0_MOON;
        p.l0_sky = CLOUD_W_RDR_FAIR_L0_SKY;
        p.l0_amb = CLOUD_W_RDR_FAIR_L0_AMB;
        p.l0_abs = CLOUD_W_RDR_FAIR_L0_ABS;
        p.l0_lum = CLOUD_W_RDR_FAIR_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_RDR_FAIR_L1_COV_MIN, CLOUD_W_RDR_FAIR_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_RDR_FAIR_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_RDR_FAIR_L1_THICKNESS;
        p.l1_ext = CLOUD_W_RDR_FAIR_L1_EXT;
        p.l1_sun = CLOUD_W_RDR_FAIR_L1_SUN;
        p.l1_moon = CLOUD_W_RDR_FAIR_L1_MOON;
        p.l1_sky = CLOUD_W_RDR_FAIR_L1_SKY;
        p.l1_amb = CLOUD_W_RDR_FAIR_L1_AMB;
        p.l1_abs = CLOUD_W_RDR_FAIR_L1_ABS;
        p.l1_lum = CLOUD_W_RDR_FAIR_L1_LUM;
        p.l1_type = CLOUD_W_RDR_FAIR_L1_TYPE;
        p.l1_wisps = CLOUD_W_RDR_FAIR_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_RDR_FAIR_L1_LUMP_SCALE, CLOUD_W_RDR_FAIR_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_RDR_FAIR_L1_SKIRT, CLOUD_W_RDR_FAIR_L1_WAIST, CLOUD_W_RDR_FAIR_L1_HEAD);
        p.saturation = CLOUD_W_RDR_FAIR_SAT;
        p.aerial_perspective = CLOUD_W_RDR_FAIR_AERIAL;
#endif
        return p;
#endif
#ifdef CLOUD_W_CLEAR_WIND
        p.wind_speed = CLOUD_W_CLEAR_WIND;
        p.height_offset = CLOUD_W_CLEAR_HEIGHT;
        p.wind_evolution = CLOUD_W_CLEAR_EVO;
        p.l0_coverage = float2(CLOUD_W_CLEAR_L0_COV_MIN, CLOUD_W_CLEAR_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_CLEAR_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_CLEAR_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_CLEAR_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_CLEAR_L0_THICKNESS;
        p.l0_ext = CLOUD_W_CLEAR_L0_EXT;
        p.l0_sun = CLOUD_W_CLEAR_L0_SUN;
        p.l0_moon = CLOUD_W_CLEAR_L0_MOON;
        p.l0_sky = CLOUD_W_CLEAR_L0_SKY;
        p.l0_amb = CLOUD_W_CLEAR_L0_AMB;
        p.l0_abs = CLOUD_W_CLEAR_L0_ABS;
        p.l0_lum = CLOUD_W_CLEAR_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_CLEAR_L1_COV_MIN, CLOUD_W_CLEAR_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_CLEAR_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_CLEAR_L1_THICKNESS;
        p.l1_ext = CLOUD_W_CLEAR_L1_EXT;
        p.l1_sun = CLOUD_W_CLEAR_L1_SUN;
        p.l1_moon = CLOUD_W_CLEAR_L1_MOON;
        p.l1_sky = CLOUD_W_CLEAR_L1_SKY;
        p.l1_amb = CLOUD_W_CLEAR_L1_AMB;
        p.l1_abs = CLOUD_W_CLEAR_L1_ABS;
        p.l1_lum = CLOUD_W_CLEAR_L1_LUM;
        p.l1_type = CLOUD_W_CLEAR_L1_TYPE;
        p.l1_wisps = CLOUD_W_CLEAR_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_CLEAR_L1_LUMP_SCALE, CLOUD_W_CLEAR_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_CLEAR_L1_SKIRT, CLOUD_W_CLEAR_L1_WAIST, CLOUD_W_CLEAR_L1_HEAD);
#ifdef CLOUD_W_CLEAR_SAT
        p.saturation = CLOUD_W_CLEAR_SAT;
        p.aerial_perspective = CLOUD_W_CLEAR_AERIAL;
#endif
#endif
    }
    else if (preset_id == 2) { // RDR1 Cloudy (exact GTA V Legacy Clouds preset)
#if defined(RFX_RDR1_ENGINE)
#ifdef CLOUD_W_RDR_CLOUDY_WIND
        p.wind_speed = CLOUD_W_RDR_CLOUDY_WIND;
        p.height_offset = CLOUD_W_RDR_CLOUDY_HEIGHT;
        p.wind_evolution = CLOUD_W_RDR_CLOUDY_EVO;
        p.l0_coverage = float2(CLOUD_W_RDR_CLOUDY_L0_COV_MIN, CLOUD_W_RDR_CLOUDY_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_RDR_CLOUDY_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_RDR_CLOUDY_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_RDR_CLOUDY_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_RDR_CLOUDY_L0_THICKNESS;
        p.l0_ext = CLOUD_W_RDR_CLOUDY_L0_EXT;
        p.l0_sun = CLOUD_W_RDR_CLOUDY_L0_SUN;
        p.l0_moon = CLOUD_W_RDR_CLOUDY_L0_MOON;
        p.l0_sky = CLOUD_W_RDR_CLOUDY_L0_SKY;
        p.l0_amb = CLOUD_W_RDR_CLOUDY_L0_AMB;
        p.l0_abs = CLOUD_W_RDR_CLOUDY_L0_ABS;
        p.l0_lum = CLOUD_W_RDR_CLOUDY_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_RDR_CLOUDY_L1_COV_MIN, CLOUD_W_RDR_CLOUDY_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_RDR_CLOUDY_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_RDR_CLOUDY_L1_THICKNESS;
        p.l1_ext = CLOUD_W_RDR_CLOUDY_L1_EXT;
        p.l1_sun = CLOUD_W_RDR_CLOUDY_L1_SUN;
        p.l1_moon = CLOUD_W_RDR_CLOUDY_L1_MOON;
        p.l1_sky = CLOUD_W_RDR_CLOUDY_L1_SKY;
        p.l1_amb = CLOUD_W_RDR_CLOUDY_L1_AMB;
        p.l1_abs = CLOUD_W_RDR_CLOUDY_L1_ABS;
        p.l1_lum = CLOUD_W_RDR_CLOUDY_L1_LUM;
        p.l1_type = CLOUD_W_RDR_CLOUDY_L1_TYPE;
        p.l1_wisps = CLOUD_W_RDR_CLOUDY_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_RDR_CLOUDY_L1_LUMP_SCALE, CLOUD_W_RDR_CLOUDY_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_RDR_CLOUDY_L1_SKIRT, CLOUD_W_RDR_CLOUDY_L1_WAIST, CLOUD_W_RDR_CLOUDY_L1_HEAD);
        p.saturation = CLOUD_W_RDR_CLOUDY_SAT;
        p.aerial_perspective = CLOUD_W_RDR_CLOUDY_AERIAL;
#endif
        return p;
#endif
#ifdef CLOUD_W_CLOUDS_WIND
        p.wind_speed = CLOUD_W_CLOUDS_WIND;
        p.height_offset = CLOUD_W_CLOUDS_HEIGHT;
        p.wind_evolution = CLOUD_W_CLOUDS_EVO;
        p.l0_coverage = float2(CLOUD_W_CLOUDS_L0_COV_MIN, CLOUD_W_CLOUDS_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_CLOUDS_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_CLOUDS_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_CLOUDS_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_CLOUDS_L0_THICKNESS;
        p.l0_ext = CLOUD_W_CLOUDS_L0_EXT;
        p.l0_sun = CLOUD_W_CLOUDS_L0_SUN;
        p.l0_moon = CLOUD_W_CLOUDS_L0_MOON;
        p.l0_sky = CLOUD_W_CLOUDS_L0_SKY;
        p.l0_amb = CLOUD_W_CLOUDS_L0_AMB;
        p.l0_abs = CLOUD_W_CLOUDS_L0_ABS;
        p.l0_lum = CLOUD_W_CLOUDS_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_CLOUDS_L1_COV_MIN, CLOUD_W_CLOUDS_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_CLOUDS_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_CLOUDS_L1_THICKNESS;
        p.l1_ext = CLOUD_W_CLOUDS_L1_EXT;
        p.l1_sun = CLOUD_W_CLOUDS_L1_SUN;
        p.l1_moon = CLOUD_W_CLOUDS_L1_MOON;
        p.l1_sky = CLOUD_W_CLOUDS_L1_SKY;
        p.l1_amb = CLOUD_W_CLOUDS_L1_AMB;
        p.l1_abs = CLOUD_W_CLOUDS_L1_ABS;
        p.l1_lum = CLOUD_W_CLOUDS_L1_LUM;
        p.l1_type = CLOUD_W_CLOUDS_L1_TYPE;
        p.l1_wisps = CLOUD_W_CLOUDS_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_CLOUDS_L1_LUMP_SCALE, CLOUD_W_CLOUDS_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_CLOUDS_L1_SKIRT, CLOUD_W_CLOUDS_L1_WAIST, CLOUD_W_CLOUDS_L1_HEAD);
#ifdef CLOUD_W_CLOUDS_SAT
        p.saturation = CLOUD_W_CLOUDS_SAT;
        p.aerial_perspective = CLOUD_W_CLOUDS_AERIAL;
#endif
#endif
    }
    else if (preset_id == 3) { // RDR1 Rainy (exact GTA V Legacy Rain preset)
#if defined(RFX_RDR1_ENGINE)
#ifdef CLOUD_W_RDR_RAINY_WIND
        p.wind_speed = CLOUD_W_RDR_RAINY_WIND;
        p.height_offset = CLOUD_W_RDR_RAINY_HEIGHT;
        p.wind_evolution = CLOUD_W_RDR_RAINY_EVO;
        p.l0_coverage = float2(CLOUD_W_RDR_RAINY_L0_COV_MIN, CLOUD_W_RDR_RAINY_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_RDR_RAINY_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_RDR_RAINY_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_RDR_RAINY_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_RDR_RAINY_L0_THICKNESS;
        p.l0_ext = CLOUD_W_RDR_RAINY_L0_EXT;
        p.l0_sun = CLOUD_W_RDR_RAINY_L0_SUN;
        p.l0_moon = CLOUD_W_RDR_RAINY_L0_MOON;
        p.l0_sky = CLOUD_W_RDR_RAINY_L0_SKY;
        p.l0_amb = CLOUD_W_RDR_RAINY_L0_AMB;
        p.l0_abs = CLOUD_W_RDR_RAINY_L0_ABS;
        p.l0_lum = CLOUD_W_RDR_RAINY_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_RDR_RAINY_L1_COV_MIN, CLOUD_W_RDR_RAINY_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_RDR_RAINY_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_RDR_RAINY_L1_THICKNESS;
        p.l1_ext = CLOUD_W_RDR_RAINY_L1_EXT;
        p.l1_sun = CLOUD_W_RDR_RAINY_L1_SUN;
        p.l1_moon = CLOUD_W_RDR_RAINY_L1_MOON;
        p.l1_sky = CLOUD_W_RDR_RAINY_L1_SKY;
        p.l1_amb = CLOUD_W_RDR_RAINY_L1_AMB;
        p.l1_abs = CLOUD_W_RDR_RAINY_L1_ABS;
        p.l1_lum = CLOUD_W_RDR_RAINY_L1_LUM;
        p.l1_type = CLOUD_W_RDR_RAINY_L1_TYPE;
        p.l1_wisps = CLOUD_W_RDR_RAINY_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_RDR_RAINY_L1_LUMP_SCALE, CLOUD_W_RDR_RAINY_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_RDR_RAINY_L1_SKIRT, CLOUD_W_RDR_RAINY_L1_WAIST, CLOUD_W_RDR_RAINY_L1_HEAD);
        p.saturation = CLOUD_W_RDR_RAINY_SAT;
        p.aerial_perspective = CLOUD_W_RDR_RAINY_AERIAL;
#endif
        return p;
#endif
#ifdef CLOUD_W_SMOG_WIND
        p.wind_speed = CLOUD_W_SMOG_WIND;
        p.height_offset = CLOUD_W_SMOG_HEIGHT;
        p.wind_evolution = CLOUD_W_SMOG_EVO;
        p.l0_coverage = float2(CLOUD_W_SMOG_L0_COV_MIN, CLOUD_W_SMOG_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_SMOG_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_SMOG_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_SMOG_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_SMOG_L0_THICKNESS;
        p.l0_ext = CLOUD_W_SMOG_L0_EXT;
        p.l0_sun = CLOUD_W_SMOG_L0_SUN;
        p.l0_moon = CLOUD_W_SMOG_L0_MOON;
        p.l0_sky = CLOUD_W_SMOG_L0_SKY;
        p.l0_amb = CLOUD_W_SMOG_L0_AMB;
        p.l0_abs = CLOUD_W_SMOG_L0_ABS;
        p.l0_lum = CLOUD_W_SMOG_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_SMOG_L1_COV_MIN, CLOUD_W_SMOG_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_SMOG_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_SMOG_L1_THICKNESS;
        p.l1_ext = CLOUD_W_SMOG_L1_EXT;
        p.l1_sun = CLOUD_W_SMOG_L1_SUN;
        p.l1_moon = CLOUD_W_SMOG_L1_MOON;
        p.l1_sky = CLOUD_W_SMOG_L1_SKY;
        p.l1_amb = CLOUD_W_SMOG_L1_AMB;
        p.l1_abs = CLOUD_W_SMOG_L1_ABS;
        p.l1_lum = CLOUD_W_SMOG_L1_LUM;
        p.l1_type = CLOUD_W_SMOG_L1_TYPE;
        p.l1_wisps = CLOUD_W_SMOG_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_SMOG_L1_LUMP_SCALE, CLOUD_W_SMOG_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_SMOG_L1_SKIRT, CLOUD_W_SMOG_L1_WAIST, CLOUD_W_SMOG_L1_HEAD);
#ifdef CLOUD_W_SMOG_SAT
        p.saturation = CLOUD_W_SMOG_SAT;
        p.aerial_perspective = CLOUD_W_SMOG_AERIAL;
#endif
#endif
    }
    else if (preset_id == 4) { // RDR1 Stormy (exact GTA V Legacy Thunder preset)
#if defined(RFX_RDR1_ENGINE)
#ifdef CLOUD_W_RDR_STORMY_WIND
        p.wind_speed = CLOUD_W_RDR_STORMY_WIND;
        p.height_offset = CLOUD_W_RDR_STORMY_HEIGHT;
        p.wind_evolution = CLOUD_W_RDR_STORMY_EVO;
        p.l0_coverage = float2(CLOUD_W_RDR_STORMY_L0_COV_MIN, CLOUD_W_RDR_STORMY_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_RDR_STORMY_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_RDR_STORMY_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_RDR_STORMY_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_RDR_STORMY_L0_THICKNESS;
        p.l0_ext = CLOUD_W_RDR_STORMY_L0_EXT;
        p.l0_sun = CLOUD_W_RDR_STORMY_L0_SUN;
        p.l0_moon = CLOUD_W_RDR_STORMY_L0_MOON;
        p.l0_sky = CLOUD_W_RDR_STORMY_L0_SKY;
        p.l0_amb = CLOUD_W_RDR_STORMY_L0_AMB;
        p.l0_abs = CLOUD_W_RDR_STORMY_L0_ABS;
        p.l0_lum = CLOUD_W_RDR_STORMY_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_RDR_STORMY_L1_COV_MIN, CLOUD_W_RDR_STORMY_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_RDR_STORMY_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_RDR_STORMY_L1_THICKNESS;
        p.l1_ext = CLOUD_W_RDR_STORMY_L1_EXT;
        p.l1_sun = CLOUD_W_RDR_STORMY_L1_SUN;
        p.l1_moon = CLOUD_W_RDR_STORMY_L1_MOON;
        p.l1_sky = CLOUD_W_RDR_STORMY_L1_SKY;
        p.l1_amb = CLOUD_W_RDR_STORMY_L1_AMB;
        p.l1_abs = CLOUD_W_RDR_STORMY_L1_ABS;
        p.l1_lum = CLOUD_W_RDR_STORMY_L1_LUM;
        p.l1_type = CLOUD_W_RDR_STORMY_L1_TYPE;
        p.l1_wisps = CLOUD_W_RDR_STORMY_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_RDR_STORMY_L1_LUMP_SCALE, CLOUD_W_RDR_STORMY_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_RDR_STORMY_L1_SKIRT, CLOUD_W_RDR_STORMY_L1_WAIST, CLOUD_W_RDR_STORMY_L1_HEAD);
        p.saturation = CLOUD_W_RDR_STORMY_SAT;
        p.aerial_perspective = CLOUD_W_RDR_STORMY_AERIAL;
#endif
        return p;
#endif
#ifdef CLOUD_W_FOGGY_WIND
        p.wind_speed = CLOUD_W_FOGGY_WIND;
        p.height_offset = CLOUD_W_FOGGY_HEIGHT;
        p.wind_evolution = CLOUD_W_FOGGY_EVO;
        p.l0_coverage = float2(CLOUD_W_FOGGY_L0_COV_MIN, CLOUD_W_FOGGY_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_FOGGY_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_FOGGY_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_FOGGY_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_FOGGY_L0_THICKNESS;
        p.l0_ext = CLOUD_W_FOGGY_L0_EXT;
        p.l0_sun = CLOUD_W_FOGGY_L0_SUN;
        p.l0_moon = CLOUD_W_FOGGY_L0_MOON;
        p.l0_sky = CLOUD_W_FOGGY_L0_SKY;
        p.l0_amb = CLOUD_W_FOGGY_L0_AMB;
        p.l0_abs = CLOUD_W_FOGGY_L0_ABS;
        p.l0_lum = CLOUD_W_FOGGY_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_FOGGY_L1_COV_MIN, CLOUD_W_FOGGY_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_FOGGY_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_FOGGY_L1_THICKNESS;
        p.l1_ext = CLOUD_W_FOGGY_L1_EXT;
        p.l1_sun = CLOUD_W_FOGGY_L1_SUN;
        p.l1_moon = CLOUD_W_FOGGY_L1_MOON;
        p.l1_sky = CLOUD_W_FOGGY_L1_SKY;
        p.l1_amb = CLOUD_W_FOGGY_L1_AMB;
        p.l1_abs = CLOUD_W_FOGGY_L1_ABS;
        p.l1_lum = CLOUD_W_FOGGY_L1_LUM;
        p.l1_type = CLOUD_W_FOGGY_L1_TYPE;
        p.l1_wisps = CLOUD_W_FOGGY_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_FOGGY_L1_LUMP_SCALE, CLOUD_W_FOGGY_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_FOGGY_L1_SKIRT, CLOUD_W_FOGGY_L1_WAIST, CLOUD_W_FOGGY_L1_HEAD);
#ifdef CLOUD_W_FOGGY_SAT
        p.saturation = CLOUD_W_FOGGY_SAT;
        p.aerial_perspective = CLOUD_W_FOGGY_AERIAL;
#endif
#endif
    }
    else if (preset_id == 5) { // RDR1 Snowy (exact GTA V Legacy Snow preset)
#if defined(RFX_RDR1_ENGINE)
#ifdef CLOUD_W_RDR_SNOWY_WIND
        p.wind_speed = CLOUD_W_RDR_SNOWY_WIND;
        p.height_offset = CLOUD_W_RDR_SNOWY_HEIGHT;
        p.wind_evolution = CLOUD_W_RDR_SNOWY_EVO;
        p.l0_coverage = float2(CLOUD_W_RDR_SNOWY_L0_COV_MIN, CLOUD_W_RDR_SNOWY_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_RDR_SNOWY_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_RDR_SNOWY_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_RDR_SNOWY_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_RDR_SNOWY_L0_THICKNESS;
        p.l0_ext = CLOUD_W_RDR_SNOWY_L0_EXT;
        p.l0_sun = CLOUD_W_RDR_SNOWY_L0_SUN;
        p.l0_moon = CLOUD_W_RDR_SNOWY_L0_MOON;
        p.l0_sky = CLOUD_W_RDR_SNOWY_L0_SKY;
        p.l0_amb = CLOUD_W_RDR_SNOWY_L0_AMB;
        p.l0_abs = CLOUD_W_RDR_SNOWY_L0_ABS;
        p.l0_lum = CLOUD_W_RDR_SNOWY_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_RDR_SNOWY_L1_COV_MIN, CLOUD_W_RDR_SNOWY_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_RDR_SNOWY_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_RDR_SNOWY_L1_THICKNESS;
        p.l1_ext = CLOUD_W_RDR_SNOWY_L1_EXT;
        p.l1_sun = CLOUD_W_RDR_SNOWY_L1_SUN;
        p.l1_moon = CLOUD_W_RDR_SNOWY_L1_MOON;
        p.l1_sky = CLOUD_W_RDR_SNOWY_L1_SKY;
        p.l1_amb = CLOUD_W_RDR_SNOWY_L1_AMB;
        p.l1_abs = CLOUD_W_RDR_SNOWY_L1_ABS;
        p.l1_lum = CLOUD_W_RDR_SNOWY_L1_LUM;
        p.l1_type = CLOUD_W_RDR_SNOWY_L1_TYPE;
        p.l1_wisps = CLOUD_W_RDR_SNOWY_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_RDR_SNOWY_L1_LUMP_SCALE, CLOUD_W_RDR_SNOWY_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_RDR_SNOWY_L1_SKIRT, CLOUD_W_RDR_SNOWY_L1_WAIST, CLOUD_W_RDR_SNOWY_L1_HEAD);
        p.saturation = CLOUD_W_RDR_SNOWY_SAT;
        p.aerial_perspective = CLOUD_W_RDR_SNOWY_AERIAL;
#endif
        return p;
#endif
#ifdef CLOUD_W_OVERCAST_WIND
        p.wind_speed = CLOUD_W_OVERCAST_WIND;
        p.height_offset = CLOUD_W_OVERCAST_HEIGHT;
        p.wind_evolution = CLOUD_W_OVERCAST_EVO;
        p.l0_coverage = float2(CLOUD_W_OVERCAST_L0_COV_MIN, CLOUD_W_OVERCAST_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_OVERCAST_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_OVERCAST_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_OVERCAST_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_OVERCAST_L0_THICKNESS;
        p.l0_ext = CLOUD_W_OVERCAST_L0_EXT;
        p.l0_sun = CLOUD_W_OVERCAST_L0_SUN;
        p.l0_moon = CLOUD_W_OVERCAST_L0_MOON;
        p.l0_sky = CLOUD_W_OVERCAST_L0_SKY;
        p.l0_amb = CLOUD_W_OVERCAST_L0_AMB;
        p.l0_abs = CLOUD_W_OVERCAST_L0_ABS;
        p.l0_lum = CLOUD_W_OVERCAST_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_OVERCAST_L1_COV_MIN, CLOUD_W_OVERCAST_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_OVERCAST_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_OVERCAST_L1_THICKNESS;
        p.l1_ext = CLOUD_W_OVERCAST_L1_EXT;
        p.l1_sun = CLOUD_W_OVERCAST_L1_SUN;
        p.l1_moon = CLOUD_W_OVERCAST_L1_MOON;
        p.l1_sky = CLOUD_W_OVERCAST_L1_SKY;
        p.l1_amb = CLOUD_W_OVERCAST_L1_AMB;
        p.l1_abs = CLOUD_W_OVERCAST_L1_ABS;
        p.l1_lum = CLOUD_W_OVERCAST_L1_LUM;
        p.l1_type = CLOUD_W_OVERCAST_L1_TYPE;
        p.l1_wisps = CLOUD_W_OVERCAST_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_OVERCAST_L1_LUMP_SCALE, CLOUD_W_OVERCAST_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_OVERCAST_L1_SKIRT, CLOUD_W_OVERCAST_L1_WAIST, CLOUD_W_OVERCAST_L1_HEAD);
#ifdef CLOUD_W_OVERCAST_SAT
        p.saturation = CLOUD_W_OVERCAST_SAT;
        p.aerial_perspective = CLOUD_W_OVERCAST_AERIAL;
#endif
#endif
    }
    else if (preset_id == 6) { // Rain
#ifdef CLOUD_W_RAIN_WIND
        p.wind_speed = CLOUD_W_RAIN_WIND;
        p.height_offset = CLOUD_W_RAIN_HEIGHT;
        p.wind_evolution = CLOUD_W_RAIN_EVO;
        p.l0_coverage = float2(CLOUD_W_RAIN_L0_COV_MIN, CLOUD_W_RAIN_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_RAIN_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_RAIN_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_RAIN_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_RAIN_L0_THICKNESS;
        p.l0_ext = CLOUD_W_RAIN_L0_EXT;
        p.l0_sun = CLOUD_W_RAIN_L0_SUN;
        p.l0_moon = CLOUD_W_RAIN_L0_MOON;
        p.l0_sky = CLOUD_W_RAIN_L0_SKY;
        p.l0_amb = CLOUD_W_RAIN_L0_AMB;
        p.l0_abs = CLOUD_W_RAIN_L0_ABS;
        p.l0_lum = CLOUD_W_RAIN_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_RAIN_L1_COV_MIN, CLOUD_W_RAIN_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_RAIN_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_RAIN_L1_THICKNESS;
        p.l1_ext = CLOUD_W_RAIN_L1_EXT;
        p.l1_sun = CLOUD_W_RAIN_L1_SUN;
        p.l1_moon = CLOUD_W_RAIN_L1_MOON;
        p.l1_sky = CLOUD_W_RAIN_L1_SKY;
        p.l1_amb = CLOUD_W_RAIN_L1_AMB;
        p.l1_abs = CLOUD_W_RAIN_L1_ABS;
        p.l1_lum = CLOUD_W_RAIN_L1_LUM;
        p.l1_type = CLOUD_W_RAIN_L1_TYPE;
        p.l1_wisps = CLOUD_W_RAIN_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_RAIN_L1_LUMP_SCALE, CLOUD_W_RAIN_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_RAIN_L1_SKIRT, CLOUD_W_RAIN_L1_WAIST, CLOUD_W_RAIN_L1_HEAD);
#ifdef CLOUD_W_RAIN_SAT
        p.saturation = CLOUD_W_RAIN_SAT;
        p.aerial_perspective = CLOUD_W_RAIN_AERIAL;
#endif
#endif
    }
    else if (preset_id == 7) { // Thunder
#ifdef CLOUD_W_THUNDER_WIND
        p.wind_speed = CLOUD_W_THUNDER_WIND;
        p.height_offset = CLOUD_W_THUNDER_HEIGHT;
        p.wind_evolution = CLOUD_W_THUNDER_EVO;
        p.l0_coverage = float2(CLOUD_W_THUNDER_L0_COV_MIN, CLOUD_W_THUNDER_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_THUNDER_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_THUNDER_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_THUNDER_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_THUNDER_L0_THICKNESS;
        p.l0_ext = CLOUD_W_THUNDER_L0_EXT;
        p.l0_sun = CLOUD_W_THUNDER_L0_SUN;
        p.l0_moon = CLOUD_W_THUNDER_L0_MOON;
        p.l0_sky = CLOUD_W_THUNDER_L0_SKY;
        p.l0_amb = CLOUD_W_THUNDER_L0_AMB;
        p.l0_abs = CLOUD_W_THUNDER_L0_ABS;
        p.l0_lum = CLOUD_W_THUNDER_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_THUNDER_L1_COV_MIN, CLOUD_W_THUNDER_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_THUNDER_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_THUNDER_L1_THICKNESS;
        p.l1_ext = CLOUD_W_THUNDER_L1_EXT;
        p.l1_sun = CLOUD_W_THUNDER_L1_SUN;
        p.l1_moon = CLOUD_W_THUNDER_L1_MOON;
        p.l1_sky = CLOUD_W_THUNDER_L1_SKY;
        p.l1_amb = CLOUD_W_THUNDER_L1_AMB;
        p.l1_abs = CLOUD_W_THUNDER_L1_ABS;
        p.l1_lum = CLOUD_W_THUNDER_L1_LUM;
        p.l1_type = CLOUD_W_THUNDER_L1_TYPE;
        p.l1_wisps = CLOUD_W_THUNDER_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_THUNDER_L1_LUMP_SCALE, CLOUD_W_THUNDER_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_THUNDER_L1_SKIRT, CLOUD_W_THUNDER_L1_WAIST, CLOUD_W_THUNDER_L1_HEAD);
#ifdef CLOUD_W_THUNDER_SAT
        p.saturation = CLOUD_W_THUNDER_SAT;
        p.aerial_perspective = CLOUD_W_THUNDER_AERIAL;
#endif
#endif
    }
    else if (preset_id == 8) { // Clearing
#ifdef CLOUD_W_CLEARING_WIND
        p.wind_speed = CLOUD_W_CLEARING_WIND;
        p.height_offset = CLOUD_W_CLEARING_HEIGHT;
        p.wind_evolution = CLOUD_W_CLEARING_EVO;
        p.l0_coverage = float2(CLOUD_W_CLEARING_L0_COV_MIN, CLOUD_W_CLEARING_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_CLEARING_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_CLEARING_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_CLEARING_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_CLEARING_L0_THICKNESS;
        p.l0_ext = CLOUD_W_CLEARING_L0_EXT;
        p.l0_sun = CLOUD_W_CLEARING_L0_SUN;
        p.l0_moon = CLOUD_W_CLEARING_L0_MOON;
        p.l0_sky = CLOUD_W_CLEARING_L0_SKY;
        p.l0_amb = CLOUD_W_CLEARING_L0_AMB;
        p.l0_abs = CLOUD_W_CLEARING_L0_ABS;
        p.l0_lum = CLOUD_W_CLEARING_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_CLEARING_L1_COV_MIN, CLOUD_W_CLEARING_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_CLEARING_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_CLEARING_L1_THICKNESS;
        p.l1_ext = CLOUD_W_CLEARING_L1_EXT;
        p.l1_sun = CLOUD_W_CLEARING_L1_SUN;
        p.l1_moon = CLOUD_W_CLEARING_L1_MOON;
        p.l1_sky = CLOUD_W_CLEARING_L1_SKY;
        p.l1_amb = CLOUD_W_CLEARING_L1_AMB;
        p.l1_abs = CLOUD_W_CLEARING_L1_ABS;
        p.l1_lum = CLOUD_W_CLEARING_L1_LUM;
        p.l1_type = CLOUD_W_CLEARING_L1_TYPE;
        p.l1_wisps = CLOUD_W_CLEARING_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_CLEARING_L1_LUMP_SCALE, CLOUD_W_CLEARING_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_CLEARING_L1_SKIRT, CLOUD_W_CLEARING_L1_WAIST, CLOUD_W_CLEARING_L1_HEAD);
#ifdef CLOUD_W_CLEARING_SAT
        p.saturation = CLOUD_W_CLEARING_SAT;
        p.aerial_perspective = CLOUD_W_CLEARING_AERIAL;
#endif
#endif
    }
    else if (preset_id == 9) { // Neutral
#ifdef CLOUD_W_NEUTRAL_WIND
        p.wind_speed = CLOUD_W_NEUTRAL_WIND;
        p.height_offset = CLOUD_W_NEUTRAL_HEIGHT;
        p.wind_evolution = CLOUD_W_NEUTRAL_EVO;
        p.l0_coverage = float2(CLOUD_W_NEUTRAL_L0_COV_MIN, CLOUD_W_NEUTRAL_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_NEUTRAL_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_NEUTRAL_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_NEUTRAL_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_NEUTRAL_L0_THICKNESS;
        p.l0_ext = CLOUD_W_NEUTRAL_L0_EXT;
        p.l0_sun = CLOUD_W_NEUTRAL_L0_SUN;
        p.l0_moon = CLOUD_W_NEUTRAL_L0_MOON;
        p.l0_sky = CLOUD_W_NEUTRAL_L0_SKY;
        p.l0_amb = CLOUD_W_NEUTRAL_L0_AMB;
        p.l0_abs = CLOUD_W_NEUTRAL_L0_ABS;
        p.l0_lum = CLOUD_W_NEUTRAL_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_NEUTRAL_L1_COV_MIN, CLOUD_W_NEUTRAL_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_NEUTRAL_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_NEUTRAL_L1_THICKNESS;
        p.l1_ext = CLOUD_W_NEUTRAL_L1_EXT;
        p.l1_sun = CLOUD_W_NEUTRAL_L1_SUN;
        p.l1_moon = CLOUD_W_NEUTRAL_L1_MOON;
        p.l1_sky = CLOUD_W_NEUTRAL_L1_SKY;
        p.l1_amb = CLOUD_W_NEUTRAL_L1_AMB;
        p.l1_abs = CLOUD_W_NEUTRAL_L1_ABS;
        p.l1_lum = CLOUD_W_NEUTRAL_L1_LUM;
        p.l1_type = CLOUD_W_NEUTRAL_L1_TYPE;
        p.l1_wisps = CLOUD_W_NEUTRAL_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_NEUTRAL_L1_LUMP_SCALE, CLOUD_W_NEUTRAL_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_NEUTRAL_L1_SKIRT, CLOUD_W_NEUTRAL_L1_WAIST, CLOUD_W_NEUTRAL_L1_HEAD);
#ifdef CLOUD_W_NEUTRAL_SAT
        p.saturation = CLOUD_W_NEUTRAL_SAT;
        p.aerial_perspective = CLOUD_W_NEUTRAL_AERIAL;
#endif
#endif
    }
    else if (preset_id == 10) { // Snow
#ifdef CLOUD_W_SNOW_WIND
        p.wind_speed = CLOUD_W_SNOW_WIND;
        p.height_offset = CLOUD_W_SNOW_HEIGHT;
        p.wind_evolution = CLOUD_W_SNOW_EVO;
        p.l0_coverage = float2(CLOUD_W_SNOW_L0_COV_MIN, CLOUD_W_SNOW_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_SNOW_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_SNOW_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_SNOW_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_SNOW_L0_THICKNESS;
        p.l0_ext = CLOUD_W_SNOW_L0_EXT;
        p.l0_sun = CLOUD_W_SNOW_L0_SUN;
        p.l0_moon = CLOUD_W_SNOW_L0_MOON;
        p.l0_sky = CLOUD_W_SNOW_L0_SKY;
        p.l0_amb = CLOUD_W_SNOW_L0_AMB;
        p.l0_abs = CLOUD_W_SNOW_L0_ABS;
        p.l0_lum = CLOUD_W_SNOW_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_SNOW_L1_COV_MIN, CLOUD_W_SNOW_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_SNOW_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_SNOW_L1_THICKNESS;
        p.l1_ext = CLOUD_W_SNOW_L1_EXT;
        p.l1_sun = CLOUD_W_SNOW_L1_SUN;
        p.l1_moon = CLOUD_W_SNOW_L1_MOON;
        p.l1_sky = CLOUD_W_SNOW_L1_SKY;
        p.l1_amb = CLOUD_W_SNOW_L1_AMB;
        p.l1_abs = CLOUD_W_SNOW_L1_ABS;
        p.l1_lum = CLOUD_W_SNOW_L1_LUM;
        p.l1_type = CLOUD_W_SNOW_L1_TYPE;
        p.l1_wisps = CLOUD_W_SNOW_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_SNOW_L1_LUMP_SCALE, CLOUD_W_SNOW_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_SNOW_L1_SKIRT, CLOUD_W_SNOW_L1_WAIST, CLOUD_W_SNOW_L1_HEAD);
#ifdef CLOUD_W_SNOW_SAT
        p.saturation = CLOUD_W_SNOW_SAT;
        p.aerial_perspective = CLOUD_W_SNOW_AERIAL;
#endif
#endif
    }
    else if (preset_id == 11) { // Blizzard
#ifdef CLOUD_W_BLIZZARD_WIND
        p.wind_speed = CLOUD_W_BLIZZARD_WIND;
        p.height_offset = CLOUD_W_BLIZZARD_HEIGHT;
        p.wind_evolution = CLOUD_W_BLIZZARD_EVO;
        p.l0_coverage = float2(CLOUD_W_BLIZZARD_L0_COV_MIN, CLOUD_W_BLIZZARD_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_BLIZZARD_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_BLIZZARD_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_BLIZZARD_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_BLIZZARD_L0_THICKNESS;
        p.l0_ext = CLOUD_W_BLIZZARD_L0_EXT;
        p.l0_sun = CLOUD_W_BLIZZARD_L0_SUN;
        p.l0_moon = CLOUD_W_BLIZZARD_L0_MOON;
        p.l0_sky = CLOUD_W_BLIZZARD_L0_SKY;
        p.l0_amb = CLOUD_W_BLIZZARD_L0_AMB;
        p.l0_abs = CLOUD_W_BLIZZARD_L0_ABS;
        p.l0_lum = CLOUD_W_BLIZZARD_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_BLIZZARD_L1_COV_MIN, CLOUD_W_BLIZZARD_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_BLIZZARD_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_BLIZZARD_L1_THICKNESS;
        p.l1_ext = CLOUD_W_BLIZZARD_L1_EXT;
        p.l1_sun = CLOUD_W_BLIZZARD_L1_SUN;
        p.l1_moon = CLOUD_W_BLIZZARD_L1_MOON;
        p.l1_sky = CLOUD_W_BLIZZARD_L1_SKY;
        p.l1_amb = CLOUD_W_BLIZZARD_L1_AMB;
        p.l1_abs = CLOUD_W_BLIZZARD_L1_ABS;
        p.l1_lum = CLOUD_W_BLIZZARD_L1_LUM;
        p.l1_type = CLOUD_W_BLIZZARD_L1_TYPE;
        p.l1_wisps = CLOUD_W_BLIZZARD_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_BLIZZARD_L1_LUMP_SCALE, CLOUD_W_BLIZZARD_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_BLIZZARD_L1_SKIRT, CLOUD_W_BLIZZARD_L1_WAIST, CLOUD_W_BLIZZARD_L1_HEAD);
#ifdef CLOUD_W_BLIZZARD_SAT
        p.saturation = CLOUD_W_BLIZZARD_SAT;
        p.aerial_perspective = CLOUD_W_BLIZZARD_AERIAL;
#endif
#endif
    }
    else if (preset_id == 12) { // SnowLight
#ifdef CLOUD_W_SNOWLIGHT_WIND
        p.wind_speed = CLOUD_W_SNOWLIGHT_WIND;
        p.height_offset = CLOUD_W_SNOWLIGHT_HEIGHT;
        p.wind_evolution = CLOUD_W_SNOWLIGHT_EVO;
        p.l0_coverage = float2(CLOUD_W_SNOWLIGHT_L0_COV_MIN, CLOUD_W_SNOWLIGHT_L0_COV_MAX);
        p.l0_cumulus_stratus_blend = CLOUD_W_SNOWLIGHT_L0_STRATUS;
        p.l0_extinction_coeff = CLOUD_W_SNOWLIGHT_L0_EXT_COEFF;
        p.cumulus_altitude = CLOUD_W_SNOWLIGHT_L0_ALT + p.height_offset;
        p.l0_thickness = CLOUD_W_SNOWLIGHT_L0_THICKNESS;
        p.l0_ext = CLOUD_W_SNOWLIGHT_L0_EXT;
        p.l0_sun = CLOUD_W_SNOWLIGHT_L0_SUN;
        p.l0_moon = CLOUD_W_SNOWLIGHT_L0_MOON;
        p.l0_sky = CLOUD_W_SNOWLIGHT_L0_SKY;
        p.l0_amb = CLOUD_W_SNOWLIGHT_L0_AMB;
        p.l0_abs = CLOUD_W_SNOWLIGHT_L0_ABS;
        p.l0_lum = CLOUD_W_SNOWLIGHT_L0_LUM;
        p.l1_coverage = float2(CLOUD_W_SNOWLIGHT_L1_COV_MIN, CLOUD_W_SNOWLIGHT_L1_COV_MAX);
        p.altocumulus_altitude = CLOUD_W_SNOWLIGHT_L1_ALT + p.height_offset;
        p.l1_thickness = CLOUD_W_SNOWLIGHT_L1_THICKNESS;
        p.l1_ext = CLOUD_W_SNOWLIGHT_L1_EXT;
        p.l1_sun = CLOUD_W_SNOWLIGHT_L1_SUN;
        p.l1_moon = CLOUD_W_SNOWLIGHT_L1_MOON;
        p.l1_sky = CLOUD_W_SNOWLIGHT_L1_SKY;
        p.l1_amb = CLOUD_W_SNOWLIGHT_L1_AMB;
        p.l1_abs = CLOUD_W_SNOWLIGHT_L1_ABS;
        p.l1_lum = CLOUD_W_SNOWLIGHT_L1_LUM;
        p.l1_type = CLOUD_W_SNOWLIGHT_L1_TYPE;
        p.l1_wisps = CLOUD_W_SNOWLIGHT_L1_WISPS;
        p.l1_lump = float2(CLOUD_W_SNOWLIGHT_L1_LUMP_SCALE, CLOUD_W_SNOWLIGHT_L1_LUMPINESS);
        p.l1_band = float3(CLOUD_W_SNOWLIGHT_L1_SKIRT, CLOUD_W_SNOWLIGHT_L1_WAIST, CLOUD_W_SNOWLIGHT_L1_HEAD);
#ifdef CLOUD_W_SNOWLIGHT_SAT
        p.saturation = CLOUD_W_SNOWLIGHT_SAT;
        p.aerial_perspective = CLOUD_W_SNOWLIGHT_AERIAL;
#endif
#endif
    }
    return p;
}

// ----------------------------------------------------------------------------
// Native GTA V Weather Mapping:
// Translates GTA V native 1-based weather ID (from sky_plane_inten = -ID)
// into the respective cloud preset:
//  1 = EXTRASUNNY  -> Preset 1 (ExtraSunny)
//  2 = CLEAR       -> Preset 0 (Clear)
//  3 = CLOUDS      -> Preset 2 (Clouds)
//  4 = SMOG        -> Preset 7 (Smog)
//  5 = FOGGY       -> Preset 8 (Foggy)
//  6 = OVERCAST    -> Preset 3 (Overcast)
//  7 = RAIN        -> Preset 4 (Rain)
//  8 = THUNDER     -> Preset 6 (Thunder)
//  9 = CLEARING    -> Preset 5 (Clearing)
// 10 = NEUTRAL     -> Preset 12 (Neutral)
// 11 = SNOW        -> Preset 9 (Snow)
// 12 = BLIZZARD    -> Preset 10 (Blizzard)
// 13 = SNOWLIGHT   -> Preset 11 (SnowLight)
// ----------------------------------------------------------------------------
// ----------------------------------------------------------------------------
// GTA V Native Weather ID -> Preset ID (1:1 direct mapping)
// 1 = EXTRASUNNY   -> Preset 0 (ExtraSunny)
// 2 = CLEAR        -> Preset 1 (Clear)
// 3 = CLOUDS       -> Preset 2 (Clouds)
// 4 = SMOG         -> Preset 3 (Smog)
// 5 = FOGGY        -> Preset 4 (Foggy)
// 6 = OVERCAST     -> Preset 5 (Overcast)
// 7 = RAIN         -> Preset 6 (Rain)
// 8 = THUNDER      -> Preset 7 (Thunder)
// 9 = CLEARING     -> Preset 8 (Clearing)
// 10 = NEUTRAL     -> Preset 9 (Neutral)
// 11 = SNOW        -> Preset 10 (Snow)
// 12 = BLIZZARD    -> Preset 11 (Blizzard)
// 13 = SNOWLIGHT   -> Preset 12 (SnowLight)
// ----------------------------------------------------------------------------
// Blends two presets component by component.
//
// The weather tag is a timecycle value, so the engine interpolates it: a
// transition from CLEAR to OVERCAST sweeps it continuously from 2 to 6. Rounding
// that to the nearest preset walked the intervening indices one whole step at a
// time -- CLOUDS, SMOG, FOGGY -- and each step moved coverage, altitude and
// thickness at once, which read as a series of pops rather than weather
// changing. Following the tag continuously walks the same path smoothly.
//
// Altitudes and thicknesses are blended like everything else. They are metres
// rather than ratios, so a linear blend moves the deck through the intermediate
// heights instead of teleporting it.
// A layer one weather has and the other does not (ExtraSunny's L1 at 800 m
// against Clear's empty L1 at 1800 m) fades out by its coverage alone. Its
// height, thickness, shape and lighting stay those of the weather that has it,
// so it does not climb a kilometre or change shape while it fades.
float rfx_layer_blend(float cov_a, float cov_b, float t)
{
    bool on_a = cov_a >= 0.01f;
    bool on_b = cov_b >= 0.01f;
    return (on_a == on_b) ? t : (on_a ? 0.0f : 1.0f);
}

LayerParameters rfx_blend_cloud_presets(LayerParameters a, LayerParameters b, float t, float t0, float t1)
{
    LayerParameters r;
    r.wind_speed               = lerp(a.wind_speed, b.wind_speed, t);
    r.height_offset            = lerp(a.height_offset, b.height_offset, t);
    r.wind_evolution           = lerp(a.wind_evolution, b.wind_evolution, t);

    r.l0_coverage              = lerp(a.l0_coverage, b.l0_coverage, t);
    r.l0_cumulus_stratus_blend = lerp(a.l0_cumulus_stratus_blend, b.l0_cumulus_stratus_blend, t0);
    // Read by both layers' extinction, so it follows the weather, not a layer.
    r.l0_extinction_coeff      = lerp(a.l0_extinction_coeff, b.l0_extinction_coeff, t);
    r.l0_thickness             = lerp(a.l0_thickness, b.l0_thickness, t0);
    r.cumulus_altitude         = lerp(a.cumulus_altitude, b.cumulus_altitude, t0);
    r.l0_ext                   = lerp(a.l0_ext, b.l0_ext, t0);
    r.l0_amb                   = lerp(a.l0_amb, b.l0_amb, t0);
    r.l0_abs                   = lerp(a.l0_abs, b.l0_abs, t0);
    r.l0_lum                   = lerp(a.l0_lum, b.l0_lum, t0);
    r.l0_sun                   = lerp(a.l0_sun, b.l0_sun, t0);
    r.l0_sky                   = lerp(a.l0_sky, b.l0_sky, t0);
    r.l0_moon                  = lerp(a.l0_moon, b.l0_moon, t0);

    r.l1_coverage              = lerp(a.l1_coverage, b.l1_coverage, t);
    // A column of the atlas, so it cannot blend: it switches halfway.
    r.l1_type                  = (t1 < 0.5f) ? a.l1_type : b.l1_type;
    r.l1_wisps                 = lerp(a.l1_wisps, b.l1_wisps, t1);
    r.l1_lump                  = lerp(a.l1_lump, b.l1_lump, t1);
    r.l1_band                  = lerp(a.l1_band, b.l1_band, t1);
    r.l1_thickness             = lerp(a.l1_thickness, b.l1_thickness, t1);
    r.altocumulus_altitude     = lerp(a.altocumulus_altitude, b.altocumulus_altitude, t1);
    r.l1_ext                   = lerp(a.l1_ext, b.l1_ext, t1);
    r.l1_amb                   = lerp(a.l1_amb, b.l1_amb, t1);
    r.l1_abs                   = lerp(a.l1_abs, b.l1_abs, t1);
    r.l1_lum                   = lerp(a.l1_lum, b.l1_lum, t1);
    r.l1_sun                   = lerp(a.l1_sun, b.l1_sun, t1);
    r.l1_sky                   = lerp(a.l1_sky, b.l1_sky, t1);
    r.l1_moon                  = lerp(a.l1_moon, b.l1_moon, t1);

    r.saturation               = lerp(a.saturation, b.saturation, t);
    r.aerial_perspective       = lerp(a.aerial_perspective, b.aerial_perspective, t);
    return r;
}

LayerParameters lerp_cloud_presets(LayerParameters a, LayerParameters b, float t)
{
    return rfx_blend_cloud_presets(a, b, t, rfx_layer_blend(a.l0_coverage.y, b.l0_coverage.y, t),
                                 rfx_layer_blend(a.l1_coverage.y, b.l1_coverage.y, t));
}

#if defined(RFX_RDR1_ENGINE)
LayerParameters rfx_rdr1_cloud_parameters()
{
    float weights[6];
    rfx_rdr1_cloud_weights(rfx_sky_g(13u).w, rfx_sky_g(14u).x, weights);
    LayerParameters params = (LayerParameters)0;
    float total = 0.0f;
    float total_l0 = 0.0f;
    float total_l1 = 0.0f;
    [loop] for (int p = 0; p < 6; ++p) {
        float w = weights[p];
        g_l1_weather_weights[p] = 0.0f;
        if (w <= 0.0f) continue;
        LayerParameters preset = get_cloud_weather_preset(p);
        float w0 = preset.l0_coverage.y >= 0.01f ? w : 0.0f;
        float w1 = preset.l1_coverage.y >= 0.01f ? w : 0.0f;
        g_l1_weather_weights[p] = w1;
        if (total == 0.0f) {
            params = preset;
        } else {
            params = rfx_blend_cloud_presets(params, preset, w / (total + w),
                w0 / max(total_l0 + w0, 1e-8f), w1 / max(total_l1 + w1, 1e-8f));
        }
        total += w;
        total_l0 += w0;
        total_l1 += w1;
    }
    return params;
}
#endif

// ============================================================================
// Active Cloud Parameters with Live Tuning & Panic Safeguards
// Resolves the active weather preset and applies master global modifiers.
// Supports automatic GTA V weather detection from timecycle sky_plane_r (c6.x)
// with discrete nearest weather locking and panic safeguards against untagged mods.
// ============================================================================
LayerParameters get_active_cloud_parameters()
{
#if defined(RFX_RDR1_ENGINE)
    LayerParameters params = rfx_rdr1_cloud_parameters();
#else
    LayerParameters params;
    bool auto_active = false;
#ifdef CLOUD_WEATHER_AUTO
    auto_active = (CLOUD_WEATHER_AUTO > 0.5f);
#endif

    float raw_tag = 0.0f;
    bool tag_valid = false;

#if defined(GAME_SKY_TELEMETRY_AVAILABLE)
    if (GAME_SKY_TELEMETRY_AVAILABLE > 0.5f) {
        float4 c6 = GAME_SKY_PLANE_COLOR;

        if (auto_active) {
            // Panic Safeguard 1: sky_plane_r (c6.x) is the primary weather tag.
            // Valid tags are integers in range [1.0, 13.0]:
            //  1 = EXTRASUNNY
            //  2 = CLEAR
            //  3 = CLOUDS
            //  4 = SMOG
            //  5 = FOGGY
            //  6 = OVERCAST
            //  7 = RAIN
            //  8 = THUNDER
            //  9 = CLEARING
            // 10 = NEUTRAL
            // 11 = SNOW
            // 12 = BLIZZARD
            // 13 = SNOWLIGHT
            // The window starts at 1.0 rather than 0.5. An untagged timecycle
            // leaves a real colour in this channel, and sky-plane red sits in
            // [0, 1] often enough that a 0.5 floor accepts it and locks the
            // whole system to EXTRASUNNY. Nothing below the first tag is a tag.
            //
            // The upper bound keeps its half-step of slack: the tag is
            // interpolated, so a transition legitimately produces any value
            // between two integers, and only values past the last one are wrong.
            if (c6.x >= 1.0f && c6.x <= 13.0f) {
                raw_tag = c6.x;
                tag_valid = true;
            }
        }
    }
#endif

    if (tag_valid) {
        // Auto weather. The tag is followed rather than rounded: the engine
        // interpolates it across a transition, and snapping to the nearest
        // preset turned that sweep into one jump per index crossed. The two
        // presets either side of the current value are blended by the fraction
        // between them, so the same path is walked without steps.
        //
        // A trainer that jumps weather outright still lands on a single frame's
        // discontinuity, but that is the game changing weather instantly, not
        // this code inventing one.
        float tag = clamp(raw_tag, 1.0f, 13.0f);
        int lo_preset = (int)clamp(floor(tag) - 1.0f, 0.0f, 12.0f);
        int hi_preset = (int)clamp(ceil(tag) - 1.0f, 0.0f, 12.0f);
        float blend = frac(tag);
        if (lo_preset == hi_preset) {
            params = get_cloud_weather_preset(lo_preset);
        } else {
            params = lerp_cloud_presets(get_cloud_weather_preset(lo_preset),
                                        get_cloud_weather_preset(hi_preset), blend);
        }
    } else {
        // Manual fallback: the ReShade dropdown, or an untagged timecycle.
        int active_preset = 1; // Clear
#ifdef CLOUD_WEATHER_PRESET
        active_preset = (int)clamp(round(CLOUD_WEATHER_PRESET), 0.0f, 12.0f);
#endif
        params = get_cloud_weather_preset(active_preset);
    }
#endif

    // Panic Safeguard 3: Sanity clamps on all resolved layer parameters
    params.wind_speed = clamp(params.wind_speed, 0.0f, 500.0f);
    params.l0_coverage = saturate(params.l0_coverage);
    params.l1_coverage = saturate(params.l1_coverage);
    params.cumulus_altitude = clamp(params.cumulus_altitude, 100.0f, 15000.0f);
    params.altocumulus_altitude = clamp(params.altocumulus_altitude, 200.0f, 25000.0f);
    params.l0_thickness = clamp(params.l0_thickness, 50.0f, 8000.0f);
    params.l1_thickness = clamp(params.l1_thickness, 50.0f, 8000.0f);
    params.saturation = clamp(params.saturation, 0.0f, 3.0f);
    params.aerial_perspective = clamp(params.aerial_perspective, 0.0f, 3.0f);

#ifdef CLOUD_SCALE
    params.l0_thickness *= max(CLOUD_SCALE, 0.1f);
    params.l1_thickness *= max(CLOUD_SCALE, 0.1f);
#endif
#ifdef CLOUD_COVER
    params.l0_coverage = saturate(params.l0_coverage * CLOUD_COVER);
    params.l1_coverage = saturate(params.l1_coverage * CLOUD_COVER);
#endif
#ifdef CLOUD_EXTINCTION
    params.l0_ext *= max(CLOUD_EXTINCTION, 0.05f);
    params.l1_ext *= max(CLOUD_EXTINCTION, 0.05f);
#endif
#ifdef CLOUD_SUN_POWER
    params.l0_sun *= CLOUD_SUN_POWER;
    params.l1_sun *= CLOUD_SUN_POWER;
#endif
#ifdef CLOUD_SKY_POWER
    params.l0_sky *= CLOUD_SKY_POWER;
    params.l1_sky *= CLOUD_SKY_POWER;
#endif

    s_cloud_evolution = params.wind_evolution;
    s_cloud_saturation = params.saturation;
    s_cloud_aerial_perspective = params.aerial_perspective;
    return params;
}

// ----------------------------------------------------------------------------
// Twilight sunlight (Cloud_TwilightSun)
// ----------------------------------------------------------------------------
// The day gate below shuts the sun off 2.3 degrees under the horizon. In GTA V
// that is 06:00 and 20:00, but dawn starts around 04:00 and dusk runs to about
// 21:30, so for two hours either side the clouds were lit by the moon alone:
// dark, grey and the wrong colour, while the timecycle still carries the
// author's dawn and dusk sun colour and brightness for those hours. Clouds a
// kilometre or more up do see the sun before the ground does, from the horizon
// where it is about to rise. This keeps the engine's sun colour on the clouds
// through that window, lit from the sun's bearing at the horizon.
//
// The weight is full down to half the depth and fades out at the full depth.
// The timecycle's own sky_sun_col and sky_sun_hdr set how bright it is, so a
// file that fades its sun at 05:00 still fades it here.
float rfx_twilight_sun_weight(float sun_elevation, float day_amount)
{
#if defined(CLOUD_TWILIGHT_SUN)
    float strength = saturate(CLOUD_TWILIGHT_SUN);
#else
    float strength = 1.0f;
#endif
#if defined(CLOUD_TWILIGHT_SUN_DEPTH)
    float depth_deg = clamp(CLOUD_TWILIGHT_SUN_DEPTH, 4.0f, 30.0f);
#else
    float depth_deg = 24.0f;
#endif
    float lo = -sin(radians(depth_deg));
    float w = smoothstep(lo, lo * 0.5f, sun_elevation);
    return w * (1.0f - day_amount) * strength;
}

// Light direction for the march. After sunset the light reaches the clouds from
// under the horizon, along the sun's compass bearing, so it lights their bases
// and the flanks facing the sunset while the tops go into shade. The elevation
// follows the sun down to Cloud_TwilightUnderlight degrees and holds there.
// Above the horizon nothing changes. Also sets s_rfx_light_below.
float3 rfx_twilight_sun_dir(float3 sun_dir)
{
#if defined(CLOUD_TWILIGHT_UNDERLIGHT)
    float under_deg = clamp(CLOUD_TWILIGHT_UNDERLIGHT, 0.0f, 20.0f);
#else
    float under_deg = 10.0f;
#endif
    float y = max(sun_dir.y, -sin(radians(under_deg)));
    s_rfx_light_top = smoothstep(0.0f, 0.26f, y);
    s_rfx_light_below = smoothstep(0.0f, -0.10f, y);
    return normalize(float3(sun_dir.x, y, sun_dir.z));
}

// Sky behind a cloud, with the stars held back harder than the rest of it
// (Cloud_StarOcclusion). The march stops before full opacity and thin parts
// pass a few percent of the background. Against a day sky that is invisible;
// against a night cloud it shows every star, and dark clouds read as
// transparent. Only the star term takes the stronger falloff.
float3 rfx_sky_behind_cloud(float3 sky, float3 stars, float transmittance)
{
#if defined(CLOUD_STAR_OCCLUSION)
    float k = clamp(CLOUD_STAR_OCCLUSION, 1.0f, 16.0f);
#else
    float k = 6.0f;
#endif
    float t = saturate(transmittance);
    float3 s = clamp(stars, 0.0f, max(sky, 0.0f));
    return (sky - s) * t + s * pow(t, k);
}

// ----------------------------------------------------------------------------
// Atmospheric Aerial Perspective Engine
// Simulates exponential barometric optical depth and directional in-scattering
// between the camera and distant cloud masses, seamlessly harmonizing cloud color
// with GTA V's native sky dome, azimuth transition, and horizon haze.
// ----------------------------------------------------------------------------
struct AtmosphericPerspectiveResult {
    float3 cloud_radiance;
    float transmittance;
};

// Fraction of a cloud's light that reaches the camera through the air in
// front of it (barometric haze, Cloud_AerialPerspective). The composite pass
// fades cloud toward whatever is drawn behind it by this.
float rfx_aerial_transmittance(float cloud_distance, float3 camPos, float3 ray_dir, float aerial_strength)
{
    // 1. Analytical Barometric Optical Depth:
    // Air density decays exponentially: rho(h) = exp(-h / H_scale)
    // Scale height for atmospheric haze / aerosols: ~3000 meters
    float cam_h = max(camPos.y, 0.0f);
    float H_scale = 3000.0f;
    float safe_cloud_dist = min(cloud_distance, 110000.0f);

    // Effective air mass path length along the ray:
    float eff_path;
    if (ray_dir.y > 0.002f) {
        // Looking up: air density decreases with altitude
        eff_path = H_scale * (1.0f - exp(-safe_cloud_dist * ray_dir.y / H_scale)) / ray_dir.y;
    } else if (ray_dir.y < -0.002f) {
        // Looking down: air density increases toward ground level.
        // Cap the effective path length to the planetary horizon distance from cam_h
        // so optical depth never explodes exponentially across downward grazing rays.
        float down_y = -ray_dir.y;
        float max_ground_dist = sqrt(max(2.0f * planet_radius * cam_h, 1e4f)) + 5000.0f;
        float capped_dist = min(safe_cloud_dist, max_ground_dist);
        float arg = min(capped_dist * down_y / H_scale, 4.0f);
        eff_path = H_scale * (exp(arg) - 1.0f) / down_y;
    } else {
        eff_path = safe_cloud_dist;
    }

    // Physical extinction coefficient (scaled by user aerial perspective slider):
    float sigma_ext = 0.000014f * aerial_strength;
    float optical_depth = sigma_ext * exp(-cam_h / H_scale) * eff_path;

    // Atmospheric transmittance: fraction of cloud light reaching camera
    float atm_transmittance = exp(-clamp(optical_depth, 0.0f, 16.0f));
    return atm_transmittance;
}

AtmosphericPerspectiveResult evaluate_atmospheric_aerial_perspective(
    float3 cloud_color,
    float cloud_transmittance,
    float cloud_distance,
    float3 camPos,
    float3 ray_dir,
    float3 sky_base_color,
    float4 backgroundSkyColor,
    float aerial_strength)
{
    AtmosphericPerspectiveResult result;
    result.cloud_radiance = cloud_color;
    result.transmittance = cloud_transmittance;

    // Early exit only if no clouds are present or ray distance is out of bounds
    if (cloud_transmittance >= 0.999f || cloud_distance >= 500000.0f) {
        return result;
    }

    float atm_transmittance = rfx_aerial_transmittance(cloud_distance, camPos, ray_dir, aerial_strength);

    // 2. Physical Air-Light In-Scattering Radiance:
#if (defined(NATIVE_SKY_SYSTEM) || defined(HOST_IS_SKY))
    // In sky dome (ps_sky_normal_*) and horizon sky plane (ps_sky_plane) hosts:
    // The pixel sitting directly behind the cloud is the actual GTA V rendered sky/fog dome (backgroundSkyColor).
    // Fading directly into backgroundSkyColor guarantees that as optical depth -> infinity,
    // the cloud dissolves with mathematical perfection into the exact sky pixels behind it
    // across all view angles, sun positions, and timecycles, with zero color mismatch or dark band.
    float3 air_light_color = (s_rfx_clear_sky_set > 0.5f) ? s_rfx_clear_sky : backgroundSkyColor.xyz;
    if (dot(air_light_color, 1.0f) < 1e-4f) {
        air_light_color = sky_base_color;
    }
#else
    // In geometry and water hosts (PS_DepthEffects, PS_WaterFLOD), backgroundSkyColor
    // is terrain or water, so it cannot be the fade target.
    // Here, air-light is the atmospheric sky dome radiance along ray_dir (scaled by hdrIntensity),
    // floored by sky_base_color * 0.85f to guarantee it never collapses to black.
    float3 sky_inscatter = get_native_sky_color(ray_dir);
    float3 air_light_color = max(sky_inscatter, sky_base_color * 0.85f);
#endif

    // 3. Physical In-Scattering & Out-Scattering Combination:
    // Out-scattering attenuates the cloud's intrinsic radiance by atmospheric transmittance.
    // In-scattering adds path air-light in front of the cloud (weighted by cloud opacity).
    float cloud_opacity = 1.0f - cloud_transmittance;
    result.cloud_radiance = cloud_color * atm_transmittance
                          + air_light_color * (1.0f - atm_transmittance) * cloud_opacity;
    result.transmittance = cloud_transmittance;

    return result;
}

// ============================================================================
// Native GTA V Sky System Entry Point
// Called from ps_sky_* pixel shaders before final exposure / tonemapping.
// Takes native GTA V world coordinates (+X = East, +Y = North, +Z = Up).
// Early-Z culls opaque terrain, buildings, and vehicles before this shader executes.
// ============================================================================
float4 RenderSkyVolumetricClouds(
    float2 pixelPos,
    float3 cameraPosition,
    float3 rayDirGTA,
    float nativeTime,
    float3 backgroundSkyColor,
    int sampleCountOverride = 0,
    float sceneDistance = -1.0f)
{
#ifdef CLOUD_ENABLE
    if (CLOUD_ENABLE < 0.5f) return float4(0.0f, 0.0f, 0.0f, 1.0f);
#endif

    // 1. Map GTA V Native Coordinates (+X=East, +Y=North, +Z=Up) to Cloud Simulation Frame (+X=East, +Y=Up, +Z=North)
    float3 camPos = float3(cameraPosition.x, cameraPosition.z, cameraPosition.y);
    float3 ray_dir = normalize(float3(rayDirGTA.x, rayDirGTA.z, rayDirGTA.y));

    // 2. Setup Camera and Culling
    float cam_height = camPos.y;
    // Distance to the nearest opaque surface along this ray, or -1 for an
    // unbounded view. Sky hosts have no depth and pass -1; the fog pass runs on
    // shaded geometry and passes the real distance, which is what makes it cheap:
    // at ground level the terrain sits tens of metres away while the deck starts
    // hundreds up, so the shell test below rejects the ray before a single sample
    // is taken. A length is invariant under the axis swizzle above, so this needs
    // no conversion.
    float distance_to_terrain = sceneDistance;
    float rawCloudDepth = 0.0f;

    // 3. Time and Dither Setup
    float dither = frac(52.9829189f * frac(dot(pixelPos, float2(0.06711056f, 0.00583715f))));
#if defined(RFX_CLOUD_PASS)
    // Golden ratio: the pattern stays put and one offset is added to every
    // pixel each frame. Sharpest and steadiest of what was tried; the march's
    // step slices can show as faint layers in L1. See README, "Cloud banding".
    dither = frac(dither + 0.61803399f * (float)(rfx_cloud_frame() & 1023u));
#endif

    // 4. Weather Presets & Parameters (with all live tuning knobs wired)
    LayerParameters params = get_active_cloud_parameters();
#if defined(RFX_RDR1_ENGINE)
    float3 motion = rfx_state_f4(RDR1_CLOUD_MOTION_SLOT).xyz;
    float2 wind_offset = motion.xy;
    s_cloud_evolution_phase = motion.z;
#elif defined(CLOUD_WIND_SPEED)
    float2 wind_offset = float2(nativeTime, nativeTime * 0.7f) * 0.001f * (params.wind_speed * CLOUD_WIND_SPEED);
#else
    float2 wind_offset = float2(nativeTime, nativeTime * 0.7f) * 0.001f * params.wind_speed;
#endif

    // 4b. Cheap geometric rejection, ahead of all the sky work below.
    //
    // The fog host runs on every shaded geometry pixel, and at ground level
    // almost none of them can see cloud: the eye sits tens of metres up and the
    // deck starts hundreds higher, so no point on the segment between the eye and
    // the surface ever reaches the layer. Testing that here costs a handful of
    // instructions and skips the telemetry reads, the sun and moon vectors, the
    // dome colour and both marches. Leaving it to the horizon cull further down
    // would mean paying for all of that on most of the screen.
    //
    // Sky hosts pass a negative distance, meaning unbounded, and never take this
    // branch, so their output is unchanged.
    float rfx_min_base = 1e9f;
    if (params.l0_coverage.y >= 0.01f) rfx_min_base = min(rfx_min_base, params.cumulus_altitude);
    if (params.l1_coverage.y >= 0.01f) rfx_min_base = min(rfx_min_base, params.altocumulus_altitude);

    // Highest altitude the ray attains before it meets the surface. A ray that
    // cannot climb to the lowest cloud base has nothing to march, so rejecting it
    // here skips the shell test and the march setup entirely.
    //
    // The range is capped at 150 m rather than applied to every scene ray. An
    // earlier form assumed a flat ray and so mis-rejected distant geometry,
    // drawing a straight threshold line across mountains; the cap keeps it near
    // the ground where that cannot happen. Opening it to the whole scene was
    // measured and returned a frame or two at most, which is inside the noise the
    // frame rate already moves through, so the cap stays.
    bool rfx_reach_reject = false;
    if (sceneDistance >= 0.0f && sceneDistance < 150.0f) {
        float rfx_max_h = max(cam_height, cam_height + ray_dir.y * sceneDistance)
                        + sceneDistance * sceneDistance * (1.0f / (2.0f * planet_radius));
        rfx_reach_reject = (rfx_max_h < rfx_min_base);
    }

    if (rfx_reach_reject) return float4(0.0f, 0.0f, 0.0f, 1.0f);

    // 5. Native GTA V Sky System Telemetry (Streamed 1:1 from b12)
    float3 sun_dir;
    float3 moon_dir;
    float3 sun_color = 0.0f;
    float3 moon_color = 0.0f;
    float3 sky_color_base = 0.0f;

#if defined(GAME_SKY_TELEMETRY_AVAILABLE)
    if (GAME_SKY_TELEMETRY_AVAILABLE > 0.5f) {
        float3 raw_sun_vec = GAME_SKY_SUN_DIRECTION;
        float3 raw_moon_vec = GAME_SKY_MOON_DIRECTION;

        if (length(GAME_SKY_SUN_POSITION) > 0.1f) raw_sun_vec = GAME_SKY_SUN_POSITION - cameraPosition;
        if (length(GAME_SKY_MOON_POSITION) > 0.1f) raw_moon_vec = GAME_SKY_MOON_POSITION - cameraPosition;

        // The position branch above checks its source; the direction fallback
        // did not, and normalizing a zero vector yields NaN for the whole march.
        float3 sun_vec_up = float3(raw_sun_vec.x, raw_sun_vec.z, raw_sun_vec.y);
        float3 moon_vec_up = float3(raw_moon_vec.x, raw_moon_vec.z, raw_moon_vec.y);
        sun_dir = (dot(sun_vec_up, sun_vec_up) > 1e-12f) ? normalize(sun_vec_up) : float3(0.0f, 1.0f, 0.0f);
        moon_dir = (dot(moon_vec_up, moon_vec_up) > 1e-12f) ? normalize(moon_vec_up) : float3(0.0f, 1.0f, 0.0f);

        float sun_elevation = sun_dir.y;
        float day_amount = smoothstep(-0.04f, 0.06f, sun_elevation);
        float night_amount = saturate(1.0f - day_amount);

        // Both of these used to be hard thresholds. The engine's sun colour fades
        // continuously through dawn and dusk, so a threshold sitting in the
        // middle of that fade flips the whole formula back and forth as the
        // value wobbles frame to frame, which reads as the colour and brightness
        // shimmering during the transition. Crossfading removes the edge.
        float3 native_sun = GAME_SKY_SUN_COLOR_HDR;
        {
            float hdr_present = smoothstep(0.004f, 0.020f, length(native_sun));
            float use_sdr = (1.0f - hdr_present) * smoothstep(0.06f, 0.14f, day_amount);
            native_sun = lerp(native_sun, GAME_SKY_SUN_COLOR_SDR * 2.0f, use_sdr);
        }
        native_sun = rfx_low_sun_cap(native_sun, sun_elevation);
        float tw_sun = rfx_twilight_sun_weight(sun_elevation, day_amount);
        sun_dir = rfx_twilight_sun_dir(sun_dir);
        // night_amount without the twilight hours: what the moon and the night
        // grade still own once the twilight sun has taken over.
        float dark_amount = night_amount * (1.0f - tw_sun);
        sun_color = native_sun * (day_amount + tw_sun) * 1.6f;
        {
            // The stock 2-D cloud mid colour used to multiply the sun outright,
            // so any edit to the cirrus grade relit the cumulus too. Its hue is
            // now optional (CLOUD_SUN_MID_TINT, default off) and a fixed 0.7
            // stands in for its typical brightness so exposure stays put.
#if defined(CLOUD_SUN_MID_TINT)
            float mid_tint = saturate(CLOUD_SUN_MID_TINT);
#else
            float mid_tint = 0.0f;
#endif
            float mid_present = smoothstep(0.02f, 0.08f, length(GAME_SKY_CLOUD_MID_COLOR));
            sun_color *= lerp(0.7f.xxx, GAME_SKY_CLOUD_MID_COLOR, mid_present * mid_tint);
        }
#ifdef CLOUD_SUN_POWER
        sun_color *= CLOUD_SUN_POWER;
#endif

        float moon_elevation = moon_dir.y;
        float moon_visible = smoothstep(-0.02f, 0.06f, moon_elevation);
        s_rfx_moon_top = smoothstep(0.0f, 0.26f, moon_elevation);
        // The moon was a flat 1.20 that ignored both the engine's own moon
        // brightness and CLOUD_SUN_POWER, so a direct-light multiplier tuned in
        // daylight left night running at roughly three times the day's
        // direct-to-ambient contrast: lit faces blew out to white.
        float moon_energy = 1.0f;
#if defined(GAME_SKY_MOON_INTENSITY)
        moon_energy = max(GAME_SKY_MOON_INTENSITY, 0.0f);
#endif
        moon_color = GAME_SKY_MOON_COLOR * moon_visible * dark_amount * moon_energy;
        // The global sun power used to scale the moon as well, which meant no
        // sun setting could be chosen without moving night with it. The moon has
        // its own global now, and its own per-layer multiplier below.
#if defined(CLOUD_MOON_POWER)
        moon_color *= CLOUD_MOON_POWER;
#endif

        float east_west = ray_dir.x * 0.5f + 0.5f;
        float3 horizon_ambient = lerp(GAME_SKY_AZIMUTH_WEST, GAME_SKY_AZIMUTH_EAST, east_west);
#if defined(RFX_RDR1_ENGINE)
        float3 zenith_ambient = GAME_SKY_ZENITH_COLOR;
#elif defined(NATIVE_SKY_SYSTEM)
        float3 zenith_ambient = zenithTransitionColor;
        zenith_ambient = lerp(GAME_SKY_ZENITH_COLOR, zenith_ambient,
                              smoothstep(0.004f, 0.020f, length(zenith_ambient)));
#else
        float3 zenith_ambient = injectedSettingsBuffer[68].xyz; // c4: zenithTransitionColor
        zenith_ambient = lerp(GAME_SKY_ZENITH_COLOR, zenith_ambient,
                              smoothstep(0.004f, 0.020f, length(zenith_ambient)));
#endif
        float3 dome_ambient = lerp(horizon_ambient, zenith_ambient, saturate(ray_dir.y * 1.5f));

        // Night ambient floor. A timecycle that paints its night sky with fog
        // rather than the sky dome leaves dome_ambient near-black, and clouds lit
        // by nothing but the moon go flat white. Prefer the engine's own fog
        // colour and keep the constant only as a fallback when the mirror is
        // empty, so this never depends on the capture having landed.
        float3 engine_fog_ambient;
        bool have_fog_ambient = rfx_engine_fog_ambient(sun_elevation, engine_fog_ambient);
#if defined(CLOUD_FOG_AMBIENT)
        float fog_ambient_strength = CLOUD_FOG_AMBIENT;
#else
        float fog_ambient_strength = 1.0f;
#endif
        // The floor is unconditional. It used to sit in the else branch, so
        // any non-zero fog strength skipped it entirely and dome_ambient stayed
        // near-black: the difference between 0.00 and 0.01 on the slider was a
        // branch flip, not a fade, and everything away from the moon collapsed
        // to grey. The floor does the lifting; the fog colour only recolours it.
#if defined(RFX_RDR1_ENGINE)
        float3 night_sky_floor = float3(0.005f, 0.011f, 0.024f) * night_amount;
#else
        float3 night_sky_floor = float3(0.02f, 0.025f, 0.06f) * night_amount;
#endif
        dome_ambient = max(dome_ambient, night_sky_floor);

        // The engine's night fog colour is almost black in absolute terms
        // (value around 0.016), so it is useless as a brightness source. Its
        // hue is the part worth having: the blue a timecycle paints the night
        // sky with. Apply that at the ambient's own brightness.
        if (have_fog_ambient && fog_ambient_strength > 0.001f) {
            float3 luma_w = float3(0.2126f, 0.7152f, 0.0722f);
            float fog_luma = max(dot(engine_fog_ambient, luma_w), 1e-6f);
            float3 fog_chroma = engine_fog_ambient / fog_luma;
            float dome_luma = dot(dome_ambient, luma_w);
            // Take the brighter of the two. A pure chroma swap cannot rescue an
            // ambient that is already near black, which is what the sky dome
            // gives before sunrise, so the tint had nothing to colour. The fog
            // rows are almost black at night, so dome_luma still wins there and
            // the night look is unchanged.
            // Cap the fog's brightness relative to the dome. A timecycle that
            // paints its sky with fog (fog_hdr around 10) gives a fog row 5-40x
            // the dome, which made the fog colour the cloud colour and left the
            // sun nothing to shade against. The cap keeps the dawn rescue (dome
            // near black) through the absolute floor.
#if defined(CLOUD_FOG_AMBIENT_CAP)
            float fog_cap = CLOUD_FOG_AMBIENT_CAP;
#else
            float fog_cap = 3.0f;
#endif
            // Dawn and dusk are when the fog colour should reach the clouds, so
            // the cap relaxes around the horizon and holds through the day.
            float twilight_band = 1.0f - smoothstep(0.06f, 0.26f, abs(sun_elevation + 0.03f));
            fog_cap = lerp(fog_cap, max(fog_cap, 12.0f), twilight_band);
            float capped_fog_luma = min(fog_luma, max(dome_luma * fog_cap, 0.05f));
            float3 tinted = fog_chroma * max(dome_luma, capped_fog_luma);
            // The night_amount factor used to sit here, which zeroed the whole
            // control at dawn and through the day: the only hours it could act
            // on were the ones where the sky dome already had colour. The tint
            // preserves luminance, so letting it run at every hour recolours
            // without brightening.
            dome_ambient = lerp(dome_ambient, tinted, saturate(fog_ambient_strength));
        }

        // Twilight skylight. Around sunrise and sunset the sky behind a cloud
        // (before the 2-D layers) is the light that cloud is actually bathed in:
        // purple at dawn, orange and rose after sunset. Borrow its hue at the
        // ambient's own brightness so the clouds stop reading grey against it.
        if (s_rfx_clear_sky_set > 0.5f) {
#if defined(CLOUD_TWILIGHT_SKY_TINT)
            float tw_strength = saturate(CLOUD_TWILIGHT_SKY_TINT);
#else
            float tw_strength = 0.6f;
#endif
            float tw_band = 1.0f - smoothstep(0.06f, 0.26f, abs(sun_elevation + 0.03f));
            s_dbg_tw = tw_band;
            float3 lw = float3(0.2126f, 0.7152f, 0.0722f);
            float sky_l = dot(s_rfx_clear_sky, lw);
            float amb_l = dot(dome_ambient, lw);
            s_rfx_glow_w = saturate(sky_l / max(amb_l * 4.0f, 1e-4f));
            if (sky_l > 1e-5f && tw_band * tw_strength > 0.001f) {
                // Brightness too, not only hue: after sunset the dome ambient is
                // a fraction of the glowing sky behind the cloud, so a hue swap
                // alone left the clouds as dark silhouettes. Lift toward a share
                // of the sky's own luminance (Cloud_TwilightSkyTint sets the share),
                // capped at 20x the dome ambient.
                float lift_l = min(sky_l * (1.1f * tw_strength), max(amb_l, 1e-4f) * 20.0f);
                float3 sky_tinted = (s_rfx_clear_sky / sky_l) * max(amb_l, lift_l);
                dome_ambient = lerp(dome_ambient, sky_tinted, tw_band * tw_strength);
            }
        }

        // Blend with Rockstar's native cloud mid color for authentic grading
        // At night, tint toward moonlight color instead of potentially near-white cloud mid color
        float3 rockstar_cloud = GAME_SKY_CLOUD_MID_COLOR;
        {
            float3 night_cloud_tint = lerp(rockstar_cloud, GAME_SKY_MOON_COLOR * 0.15f, dark_amount);
            float mid_present = smoothstep(0.004f, 0.020f, length(rockstar_cloud));
            sky_color_base = lerp(dome_ambient, lerp(dome_ambient, night_cloud_tint, 0.35f), mid_present);
        }
#ifdef CLOUD_SKY_POWER
        sky_color_base *= CLOUD_SKY_POWER;
#endif
        s_dbg_amb = sky_color_base;

        // Night trim. lum_mult scales (direct_sun + direct_moon + ambient), so
        // scaling those three inputs here is the same arithmetic applied once
        // instead of per layer, and it reaches every layer at no extra cost.
        // night_amount is 0 in daylight, so a day-tuned look is untouched.
#if defined(CLOUD_NIGHT_LUMINANCE)
        {
            float night_trim = lerp(1.0f, CLOUD_NIGHT_LUMINANCE, dark_amount);
            sun_color      *= night_trim;
            moon_color     *= night_trim;
            sky_color_base *= night_trim;
        }
#endif
    } else
#endif
    {
        // Fallback for initial load
        sun_dir = normalize(float3(0.20f, 0.85f, 0.20f));
        moon_dir = -sun_dir;
        sun_color = float3(1.4f, 1.35f, 1.25f);
        moon_color = 0.0f;
        sky_color_base = float3(0.35f, 0.45f, 0.65f);
    }


    // 6. Early-Out Horizon & Zenith Culling
    float min_cloud_alt = 1e9f;
    if (params.l0_coverage.y >= 0.01f) min_cloud_alt = min(min_cloud_alt, params.cumulus_altitude);
    if (params.l1_coverage.y >= 0.01f) min_cloud_alt = min(min_cloud_alt, params.altocumulus_altitude);


    int samples = 48;
#ifdef CLOUD_VOLUME_SAMPLES
    samples = (int)clamp(CLOUD_VOLUME_SAMPLES, 8.0f, 96.0f);
#endif
    if (sampleCountOverride > 0) {
        // Same range the macro path clamps to. Unclamped, a negative value
        // becomes a huge uint in the march loop bound.
        samples = (int)clamp((float)sampleCountOverride, 8.0f, 96.0f);
    }

    float render_dist = 300000.0f;
#ifdef CLOUD_RENDER_DISTANCE
    render_dist = max(CLOUD_RENDER_DISTANCE, 1000.0f);
#endif


    // 7. Multi-Layer Raymarch (Direction-aware front-to-back ordering)
    RealityFXCloudsResult result = get_realityfx_clouds_not_hit();
    float w_l0 = 0.0f;
    float w_l1 = 0.0f;

    bool l1_first = (cam_height > params.altocumulus_altitude) && (ray_dir.y < 0.0f);
    if (!l1_first) {
        // March lower cumulus layer L0 first, then higher altocumulus layer L1
        // Cumulus L0
        RealityFXCloudsResult result_l0 = draw_cumulus_clouds(
            camPos, ray_dir, sky_color_base, distance_to_terrain, dither,
            wind_offset, sun_dir, moon_dir, sun_color, moon_color,
            params, samples, render_dist, false);
        w_l0 = saturate(1.0f - result_l0.transmittance);
        result = blend_layers(result, result_l0);


        // Altocumulus L1 (only if lower layers are not already opaque)
        if (result.transmittance > 0.02f && params.l1_coverage.y >= 0.01f) {
            RealityFXCloudsResult result_ac = draw_cumulus_clouds(
                camPos, ray_dir, sky_color_base, distance_to_terrain, dither,
                wind_offset, sun_dir, moon_dir, sun_color, moon_color,
                rfx_l1_layer(params), samples, render_dist, true);
            w_l1 = result.transmittance * saturate(1.0f - result_ac.transmittance);
            result = blend_layers(result, result_ac);
        }

    } else {
        // Looking down from above cumulus deck: march upper altocumulus layer L1 first, then lower cumulus layer L0

        // Altocumulus L1 (only if upper layer is not already opaque)
        if (result.transmittance > 0.02f && params.l1_coverage.y >= 0.01f) {
            RealityFXCloudsResult result_ac = draw_cumulus_clouds(
                camPos, ray_dir, sky_color_base, distance_to_terrain, dither,
                wind_offset, sun_dir, moon_dir, sun_color, moon_color,
                rfx_l1_layer(params), samples, render_dist, true);
            w_l1 = saturate(1.0f - result_ac.transmittance);
            result = blend_layers(result, result_ac);
        }


        // Cumulus L0 (only if upper layers are not already opaque)
        if (result.transmittance > 0.02f && params.l0_coverage.y >= 0.01f) {
            RealityFXCloudsResult result_l0 = draw_cumulus_clouds(
                camPos, ray_dir, sky_color_base, distance_to_terrain, dither,
                wind_offset, sun_dir, moon_dir, sun_color, moon_color,
                params, samples, render_dist, false);
            w_l0 = result.transmittance * saturate(1.0f - result_l0.transmittance);
            result = blend_layers(result, result_l0);
        }
    }

    s_rfx_cloud_dist = result.apparent_distance;
    s_rfx_sun_visibility = saturate(result.sun_visibility);
    s_rfx_moon_visibility = saturate(result.moon_visibility);
    s_rfx_top_fraction = saturate(result.top_fraction);
    s_rfx_cam_above = smoothstep(params.cumulus_altitude + 0.5f * params.l0_thickness,
                                 params.cumulus_altitude + params.l0_thickness, cam_height);
    {
        float w_sum = w_l0 + w_l1;
        float f0, f1;
        if (w_sum > 1e-4f) {
            f0 = w_l0 / w_sum;
            f1 = w_l1 / w_sum;
        } else {
            float cov_sum = max(params.l0_coverage.y + params.l1_coverage.y, 1e-4f);
            f0 = params.l0_coverage.y / cov_sum;
            f1 = params.l1_coverage.y / cov_sum;
        }
        s_rfx_sun_power  = max(params.l0_sun  * f0 + params.l1_sun  * f1, 0.0f);
        s_rfx_moon_power = max(params.l0_moon * f0 + params.l1_moon * f1, 0.0f);
        s_rfx_sky_power  = max(params.l0_sky  * f0 + params.l1_sky  * f1, 0.0f);
        s_rfx_amb_power  = max(params.l0_amb  * f0 + params.l1_amb  * f1, 0.0f);
        s_rfx_lum_power  = max(params.l0_lum  * f0 + params.l1_lum  * f1, 0.0f);
    }

    // Distance fade
    float fade = smoothstep(0.7f * render_dist, render_dist, result.apparent_distance);
    result.accumulated_light *= (1.0f - fade);
    result.transmittance = lerp(result.transmittance, 1.0f, fade);

    // Aerial perspective. The screen march leaves it to the composite pass,
    // which fades the cloud toward what is really drawn behind it (the dome
    // with its horizon haze, the fog, the horizon objects). A rebuilt sky
    // colour has no haze and reads as a dark band at the horizon.
#if !defined(RFX_CLOUD_PASS) || defined(RFX_CLOUD_PANORAMA)
    // Atmospheric Aerial Perspective
    float aerial_strength = s_cloud_aerial_perspective;
    AtmosphericPerspectiveResult atm_res = evaluate_atmospheric_aerial_perspective(
        result.accumulated_light,
        result.transmittance,
        result.apparent_distance,
        camPos,
        ray_dir,
        sky_color_base,
        float4(backgroundSkyColor, 1.0f),
        aerial_strength);
    result.accumulated_light = atm_res.cloud_radiance;
    result.transmittance = atm_res.transmittance;
#endif

    float3 cloudRadiance = max(result.accumulated_light, 0.0f);
    if (isnan(cloudRadiance.x) || isinf(cloudRadiance.x)) cloudRadiance = 0.0f;
    float cloudTransmittance = saturate(result.transmittance);
    // The march stops at 0.025 to save steps. Left in, a cloud that marched to
    // full opacity still passes 2.5% of whatever is behind it; the sun and moon
    // discs are bright enough that this reads as a sprite showing through.
    cloudTransmittance = saturate((cloudTransmittance - 0.025f) * (1.0f / 0.975f));

    // Thin-cloud light transmission. Raising the exponent on opacity pulls down
    // values that are already low, so the wispy parts of a cloud pass more of
    // the sky behind them while a solid core keeps the opacity the march
    // computed. That is the rim brightening on cloud edges, and it is why the
    // control is named for light rather than for softness.
    //
    // It fades out with distance. Applied flat it also thinned the horizon deck,
    // which is optically thick and should stay opaque, and washed out dusk.
#if defined(CLOUD_TRANSLUCENCY)
    if (CLOUD_TRANSLUCENCY > 0.001f) {
        float near_weight = 1.0f - saturate((result.apparent_distance - 12000.0f) / 26000.0f);
        float amount = CLOUD_TRANSLUCENCY * near_weight;
        if (amount > 0.001f) {
            float cloudOpacity = saturate(1.0f - cloudTransmittance);
            cloudOpacity = (cloudOpacity > 0.0001f) ? pow(cloudOpacity, 1.0f + amount) : 0.0f;
            cloudTransmittance = 1.0f - cloudOpacity;
        }
    }
#endif
    if (isnan(cloudTransmittance) || isinf(cloudTransmittance)) cloudTransmittance = 1.0f;



#if defined(CLOUD_DEBUG_VIEW)
    // 1: R = clear-sky hand-off present, G = twilight band, B = 1 when the
    //    twilight block never ran. 2: clear sky behind the cloud. 3: final
    //    cloud ambient (sky_color_base). Painted where the cloud is opaque.
    if (CLOUD_DEBUG_VIEW > 0.5f && CLOUD_DEBUG_VIEW < 3.5f && cloudTransmittance < 0.98f) {
        float3 dbg = 0.0f;
        if (CLOUD_DEBUG_VIEW < 1.5f) dbg = float3(s_rfx_clear_sky_set, max(s_dbg_tw, 0.0f), s_dbg_tw < 0.0f ? 1.0f : 0.0f);
        else if (CLOUD_DEBUG_VIEW < 2.5f) dbg = s_rfx_clear_sky;
        else dbg = s_dbg_amb;
        return float4(dbg, 0.0f);
    }
#endif
    return float4(cloudRadiance, cloudTransmittance);
}

// Backward-compatible overload with out sunOcclusion parameter
float4 RenderSkyVolumetricClouds(
    float2 pixelPos,
    float3 cameraPosition,
    float3 rayDirGTA,
    float nativeTime,
    float3 backgroundSkyColor,
    out float sunOcclusion,
    int sampleCountOverride = 0)
{
    sunOcclusion = 1.0f;
    return RenderSkyVolumetricClouds(pixelPos, cameraPosition, rayDirGTA, nativeTime, backgroundSkyColor, sampleCountOverride);
}

// ============================================================================
// Half-resolution clouds: the hosts' side
// ============================================================================
// At Half or Quarter Cloud_Resolution, the clouds are marched once per frame by
// the add-on's own passes (include/rfx_cloud_pass.hlsl), at that resolution, and
// steadied over time there. The march stops at the terrain, as the fog host's
// own march did. The sky and fog hosts then read that result here instead of
// marching every pixel themselves.
//
// The reflection hosts keep their own march. Their camera is not the one the
// pass marched for.
// ============================================================================
// Reflections: the cloud panorama
// ============================================================================
// The water reflection hosts look their ray up in the panorama the add-on's
// passes march once per frame (shaders/rfx_cloud_pano_*.hlsl) instead of
// marching themselves. Direction in GTA space (z up). Below the horizon the
// horizon row is used. Transparent while the panorama is not bound.
#if defined(RFX_CLOUD_REFLECTION)
Texture2D<float4> RfxCloudPanoTex : register(t127);

float4 rfx_sample_cloud_panorama(float3 dirGTA)
{
    uint w, h;
    RfxCloudPanoTex.GetDimensions(w, h);
    if (w == 0u || h == 0u) return float4(0.0f, 0.0f, 0.0f, 1.0f);
    float3 d = normalize(dirGTA);
    float u = atan2(d.x, d.y) * (1.0f / 6.28318530718f) + 0.5f;
    float v = 1.0f - sqrt(saturate(d.z));
    v = clamp(v, 0.5f / (float)h, 1.0f - 0.5f / (float)h);
    float4 c = RfxCloudPanoTex.SampleLevel(RFX_WrapSampler, float2(u, v), 0.0f);
    // Twice the cloud in reflections: double the radiance and the optical
    // depth (transmittance squared), or it is hard to see on the water.
    c.rgb = 2.0f * max(c.rgb, 0.0f);
    c.a = saturate(c.a);
    c.a *= c.a;
    return c;
}
#endif

#endif // RFX_CLOUDS_HLSL
