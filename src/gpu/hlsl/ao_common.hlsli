// MCLA GPU renderer -- screen-space ambient occlusion (ao.h), shared declarations.
//
// The passes (ao_depth_ps, ao_mip_ps, ao_main_ps, ao_denoise_ps, ao_apply_ps) are full-screen
// triangles on the host pass layout of host_passes.h with a push range of their own: 128 bytes,
// one AoPush for all of them, each pass reading the fields it needs. The technique is GTAO,
// Jimenez, Wu, Pesce and Jarabo, "Practical Realtime Strategies for Accurate Indirect Occlusion"
// (2016), in the arrangement of Intel's XeGTAO (MIT licence, Intel Corporation): a prefiltered
// linear depth chain, slices and steps with a squared step distribution and the horizon falloff,
// the cosine-weighted arc integral, noise rotated per pixel, a depth-aware denoise. The code here
// is written for this renderer from the paper; none of XeGTAO's source is copied.
//
// View space here: x right, y up, z forward (away from the camera, positive in front of it), the
// depth along z in the game's world units ("linear depth", t). Pixels are in the pass's own target
// pixels, y down; the guest's depth is 1 near and 0 far.

#ifndef MCLA_GPU_AO_COMMON_HLSLI
#define MCLA_GPU_AO_COMMON_HLSLI

#include "host_pass_common.hlsli"
#include "gbuffer_common.hlsli"
#include "blue_noise.hlsli"

#ifndef AO_DEPTH_MS
#define AO_DEPTH_MS 0
#endif

// The screen-space global illumination test's compilations of the denoise, the accumulation and the main
// pass (-D AO_GI=1: ao_denoise_ps, ao_temporal_ps, ao_main_ps): four channels (visibility, bounce r, g, b)
// in place of one. Without it every pass compiles to what it was before the test existed.
#ifndef AO_GI
#define AO_GI 0
#endif

struct AoPush {
  // x: the depth plane's bindless slot (the EDRAM depth target: Texture2DMS in space1 when
  //    AO_DEPTH_MS, else Texture2D in space0)
  // y: the host sample that is the guest's sample 0
  // z, w: the images this pass reads (slot of src0, src1); the depth pass reads the depth target's
  // stencil plane (the vehicles' IDs) in z, 0xFFFFFFFF for none
  uint4 slots;
  // x: slot of src2; y: the frame number the noise is shifted by; z: flags (below); w: reserved
  uint4 slots2;
  // xy: this pass's target size; zw: the size of the image it reads (the depth plane's for the
  // depth pass, the previous level's for a mip pass, the AO images' for the others)
  float4 sizes;
  // x, y: tan of the half field of view (horizontal, vertical); z: the effect radius in world
  // units; w: the falloff range as a share of the radius
  float4 lens;
  // t = (P32 - ndc * P33) / (P22 - ndc * P23), ndc = 1 - stored depth: the projection's z rows
  float4 lin;
  // x: the final power of the visibility (the intensity's); y: its floor; z: strength; w: the
  // distance fade's start
  float4 shape;
  // xyz: the direction to the sun in view space (unit length; zero when unknown); w: the ambient
  // light's luma
  float4 light;
  // x: the sun light's luma (the main pass has no use for it and takes in its place how far a vehicle's
  // samples reach on the world as a share of the radius: 0, or 1 or more, is no limit, a car blocks the
  // sky light like anything else); y: the distance fade's end; z: how far the ambient share moves towards
  // 1 (the intensity's direct share: the occlusion also darkens the sun-lit part); w: reserved (the bounce
  // light's main pass takes the far ring's reach in it)
  float4 extra;
  // The temporal pass (ao_temporal_ps) has no use for the light, the shape or the depth rows: it
  // takes lin, shape and light as the three rows of the 3x4 matrix that moves a point of this
  // frame's view space into the history's, extra.x and extra.z as the tan of the half field of view
  // (x, y) the history was made with, extra.w as the weight the history keeps, slots2.w as the
  // depth target's stencil plane slot (vehicle IDs), slots.x as the slot of the vehicle table (an
  // RGBA32F image of 4 x 24 texels, a row an ID: the same three rows for that vehicle, with the
  // camera's motion and the vehicle's own in one; texel 3 holds 1 in x for a usable row; 0xFFFFFFFF
  // none), flags bit 20 as "there is a history" and flags bit 21 as "vehicles move like the world"
  // (the pause and map view). The bounce light test's compilation (AO_GI) of that pass also takes
  // slots2.y as the slot of the depth history (R32_FLOAT), lens.z as the weight the bounce's history
  // keeps and lens.w as the width of its clip. The a-trous pass (ao_atrous_ps) takes slots2.x as its step
  // in pixels.
  //
  // The normal image's bindless slot (AoNormalAt below; 0 = none) rides where the pass has no other use for the field and the push's default is 0: the main pass (plain and bounce
  // light) in lin.y as a number (as the traced image's slot in lin.x; it is set for that pass, lin.y holds a projection row otherwise), the denoise (all three modes) and the a-trous
  // filter in slots2.w, the accumulation (both) and the contact march in the high 16 bits of slots.y (the low bits are the host sample, bindless slots are below 32768), the apply
  // in the high 16 bits of slots.w (the low 16 are the depth image's slot). The normal pass (ao_normal_ps) has its own fields, listed in its file.
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<AoPush> g_push;
#else
ConstantBuffer<AoPush> g_push : register(b0, space4);
#endif

// flags: bits 0-7 debug view (0 none), 8-11 slices, 12-15 steps, 16 low (half resolution), 17-19
// the denoise radius, 20 and 21 the temporal pass's (ao_temporal_ps.hlsl), 22-24 the apply pass's
// (ao_apply_ps.hlsl), 25 the contact shadows' filter (AoContactFilter).
uint AoView() { return g_push.slots2.z & 0xFFu; }
uint AoSlices() { return (g_push.slots2.z >> 8) & 0xFu; }
uint AoSteps() { return (g_push.slots2.z >> 12) & 0xFu; }
bool AoLow() { return (g_push.slots2.z & (1u << 16)) != 0u; }
bool AoRotatingGrid() { return (g_push.slots2.z & (1u << 26)) != 0u; }
uint AoGridPhase() { return (g_push.slots2.z >> 27) & 3u; }
float2 AoGridOffset(uint phase) { return float2(phase & 1u, phase >> 1u) * 0.5f - 0.25f; }
float2 AoCurrentGridOffset() {
#if AO_ROTATING_GRID && !AO_GI
  if (AoRotatingGrid() && AoLow()) {
    return AoGridOffset(AoGridPhase());
  }
#endif
  return float2(0.0f, 0.0f);
}
int AoDenoiseRadius() { return int((g_push.slots2.z >> 17) & 0x7u); }
// The blur's spatial sigma in pixels and the wide blur's radius (the pixels that have no history): ao_stable.h. The radius follows
// the occlusion image's height (1 up to 1.5 times 720 lines, 2 up to 2.5 times, 3 above: ao.cpp FillPush), so that the blur reaches
// as far in the picture at 4K as it does at 720p; the wide blur is one wider (2 at 720p, as it was).
float AoBlurSigma(int radius) {
  return radius >= 4 ? 2.2f : (radius == 3 ? 1.8f : (radius == 2 ? 1.4f : 0.9f));
}
int AoWideRadius() { return min(max(AoDenoiseRadius(), 1) + 1, 4); }
// The contact shadows' visibility is filtered by the pass that has this flag: the denoise pass cleans it
// instead of the occlusion's (one 3x3 pass whose weights also fall with the difference of the visibility,
// AoBilateralEdge), or, with mcla_gpu_contact_shadows_fast, the apply pass does it over the march's own
// image (AoBilateralEdgeFolded) and the denoise pass does not run.
bool AoContactFilter() { return (g_push.slots2.z & (1u << 25)) != 0u; }

// What the depth chain holds for the sky and for anything the linearisation cannot place. Also
// the largest value a half float keeps (65504) with room.
static const float kAoSky = 60000.0f;

// The depth plane's stored value at `p` (the guest's sample 0 when multisampled).
float AoLoadStored(int2 p) {
#if AO_DEPTH_MS
  return g_textures_ms[BindlessTextureMSIndex(g_push.slots.x)].Load(p, g_push.slots.y).r;
#else
  return g_textures[BindlessTexture2DIndex(g_push.slots.x)].Load(int3(p, 0)).r;
#endif
}

// The distance along the view direction of a stored depth (1 near, 0 far); kAoSky for the sky.
float AoLinearDepth(float stored) {
  const float ndc = 1.0f - saturate(stored);
  const float num = g_push.lin.z - ndc * g_push.lin.w;
  const float den = g_push.lin.x - ndc * g_push.lin.y;
  const float t = num / den;
  return (stored > 0.0f && den != 0.0f && t > 0.0f && t < kAoSky) ? t : kAoSky;
}

// The view-space position of the pixel centre `centre` (in pixels of an image `size` wide and
// high) at distance `t`.
float3 AoViewPos(float2 centre, float2 size, float t) {
  const float2 uv = (centre + AoCurrentGridOffset()) / size;
  return float3((uv.x * 2.0f - 1.0f) * g_push.lens.x * t, (1.0f - uv.y * 2.0f) * g_push.lens.y * t,
                t);
}

// exp(-0.5 x) = exp2(x * kAoNegHalfLog2e): the weights of the blurs (AoBilateral, AoBilateral4) and of the a-trous filter, one
// exp2 for a tap whose exponent is the sum of two terms.
static const float kAoNegHalfLog2e = -0.72134752044f;

// AoViewPos with `clip_scale` = 2 / size given (made once for the pass, `2.0f / size`): the same position to a rounding error,
// with a multiply where AoViewPos makes two divisions. For the loops over a pixel's neighbours and samples: the compiler
// does not take a division out of a loop (the pass's own divisions stay in the tap, and a 1 / size it is given gets folded
// with the 2 of the clip space back into a 2 / size inside the tap), so the factor is made here as the one value the tap
// multiplies by.
float3 AoViewPosInv(float2 centre, float2 clip_scale, float t) {
  centre += AoCurrentGridOffset();
  return float3((centre.x * clip_scale.x - 1.0f) * g_push.lens.x * t,
                (1.0f - centre.y * clip_scale.y) * g_push.lens.y * t, t);
}

// A linear depth image (R32_FLOAT or R16_FLOAT, bindless slot `slot`) at `p`.
float AoLoadLinear(uint slot, int2 p) {
  return g_textures[BindlessTexture2DIndex(slot)].Load(int3(p, 0)).x;
}

// WHICH PIXELS ARE VEHICLES. The depth pass (ao_depth_ps) writes one more bit into each level-0 depth: the
// lowest bit of the float, 1 for a pixel that the depth target's stencil plane gives a vehicle ID (1 to 23, as
// ao_temporal_ps's AoVehicleId) and 0 for anything else. That is one unit in the last place of a 32 bit float
// (a relative 1.2e-7 of the depth, far below anything that reads it), so every pass that reads the depth chain
// reads it as before; the main pass reads the bit (ao_main_ps: a car's reach on the road). The coarser levels
// (16 bit floats) do not keep it: a sample's flag is read from level 0 at the sample's own pixel.
bool AoIsVehicle(float level0_depth) {
  return (asuint(level0_depth) & 1u) != 0u;
}
float AoSetVehicleBit(float depth, bool vehicle) {
  return asfloat((asuint(depth) & ~1u) | (vehicle ? 1u : 0u));
}

// The view-space normal from the linear depth image `slot` of size `size` at pixel `p`, whose
// distance is `tc` and position `pc`: from the neighbour on each axis whose depth is nearer to the
// pixel's (so that a silhouette edge does not bend it), facing the camera.
float3 AoNormalFromImage(uint slot, int2 p, int2 size, float tc, float3 pc) {
  const int2 last = size - 1;
  const int2 pl = int2(max(p.x - 1, 0), p.y);
  const int2 pr = int2(min(p.x + 1, last.x), p.y);
  const int2 pt = int2(p.x, max(p.y - 1, 0));
  const int2 pb = int2(p.x, min(p.y + 1, last.y));
  const float tl = AoLoadLinear(slot, pl);
  const float tr = AoLoadLinear(slot, pr);
  const float tt = AoLoadLinear(slot, pt);
  const float tb = AoLoadLinear(slot, pb);
  const float2 fs = float2(size);
  const float3 h = abs(tl - tc) < abs(tr - tc) ? pc - AoViewPos(float2(pl) + 0.5f, fs, tl)
                                               : AoViewPos(float2(pr) + 0.5f, fs, tr) - pc;
  const float3 v = abs(tt - tc) < abs(tb - tc) ? AoViewPos(float2(pt) + 0.5f, fs, tt) - pc
                                               : pc - AoViewPos(float2(pb) + 0.5f, fs, tb);
  const float3 n = cross(v, h);
  const float len = length(n);
  return len > 1e-20f ? n / len : float3(0.0f, 0.0f, -1.0f);
}

// THE NORMAL IMAGE'S CHARACTER MARK (the image ao_normal_ps makes, not RT1): the lowest bit of x in the 16 bit unorm texel says the pixel is a
// character's skin or clothes. One step of x is 0.003 degrees, so GbOctDecode reads the texel as it is.
float2 GbNormalPack(float3 n, bool skin) {
  float2 e = GbOctEncode(n);
  float code = floor(saturate(e.x) * 65535.0f * 0.5f) * 2.0f + (skin ? 1.0f : 0.0f);
  return float2(code / 65535.0f, e.y);
}
bool GbNormalSkin(float2 texel) {
  return (uint(texel.x * 65535.0f + 0.5f) & 1u) != 0u;
}

// A CHARACTER IS LIT PAST THE SUN'S EDGE: the game's skin and cloth shaders wrap their sun light round the head and the arms, so a surface
// turned a little away from the sun still gets some. A shadow has to take it as far as it goes, or a lit band is left between the shadowed
// front and the back. kSkinSunWrap is how far past the edge (the cosine to the sun) that light is taken to reach. KEEP IN STEP with
// contact_trace.h.
static const float kSkinSunWrap = 0.25f;
static const float kSkinSunRamp = 0.15f;  // the cosine over which the shadow comes in, from -kSkinSunWrap
// The sun's part of a character's light at this cosine (what the apply takes in place of N.L).
float GbSkinSunCosine(float cosine) {
  return saturate((cosine + kSkinSunWrap) / (1.0f + kSkinSunWrap));
}
// The weight of the car's map and of the traced sun on a character's pixel.
float GbSkinSunWeight(float cosine) {
  return smoothstep(-kSkinSunWrap, kSkinSunRamp - kSkinSunWrap, cosine);
}

// THE NORMAL IMAGE (ao_normal_ps.hlsl, ao_gbuffer_normal.hlsli, ao_gbuffer.h): where the frame has the G-buffer's normal plane one pass makes the unit view-space normal of every
// pixel of the traced image once (R16G16_UNORM, octahedral: the plane's normal turned into view space where a pixel has one that faces the camera, the depth's normal, this file's
// AoNormalFromImage, where it has not) and the passes load it here. `normal_slot` is the image's bindless slot, 0 for none (the heap's reserved null texture): without the image,
// a frame without the G-buffer, or with mcla_gpu_ao_gbuffer_normals off, this is AoNormalFromImage and the pass is what it was. The slot rides in a field each pass does not
// otherwise use, where the push block's default is 0 (ao.h lists them), so a pass that is not given one reconstructs.
float3 AoNormalAt(uint normal_slot, uint depth_slot, int2 p, int2 size, float tc, float3 pc) {
  if (normal_slot == 0u) {
    return AoNormalFromImage(depth_slot, p, size, tc, pc);
  }
  return GbOctDecode(g_textures[BindlessTexture2DIndex(normal_slot)].Load(int3(p, 0)).xy);
}

// Interleaved gradient noise (Jimenez 2014) of a pixel position. The first version's per-pixel noise, kept for mcla_gpu_ao_blue_noise false. It is a lattice (a linear
// phase of the position: its spectrum is a few sharp peaks), so the sampling error it leaves after the blur and the average over frames is a diagonal lattice of
// thin lines on the road and on the kerbs (blue_noise.h has the numbers).
float AoNoise(float2 p) {
  return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

// WHICH PER-PIXEL NOISE: bit 29 of slots2.y (ao_stable.h kBlueNoiseFlag), set by ao.cpp unless mcla_gpu_ao_blue_noise is off. The tile (blue_noise.hlsli: 32 x 32
// pixels, two channels, each every value of 0 to 1 once) has no energy at the low spatial frequencies and no peak: the error of neighbouring pixels does not add up
// in any direction and the 3x3 blur takes what is left. The pass's frame shift (AoNoiseShift) is added to it as it was added to the gradient noise.
static const uint kAoNoiseBlueFlag = 1u << 29;
bool AoBlueNoise() { return (g_push.slots2.y & kAoNoiseBlueFlag) != 0u; }
// The pixel's two noises (the slice rotation's and the step offsets').
float2 AoSpatialNoise(int2 pixel) {
  if (AoBlueNoise()) {
    return BlueNoiseTile2At(pixel.x, pixel.y);
  }
  const float2 p = float2(pixel);
  return float2(AoNoise(p), AoNoise(p.yx + float2(31.0f, 11.0f)));
}
// The pixel's first noise alone (the contact march's start offset).
float AoSpatialNoise1(int2 pixel) {
  if (AoBlueNoise()) {
    return BlueNoiseTileAt(pixel.x, pixel.y, 0u);
  }
  return AoNoise(float2(pixel));
}

// The frame's shift of the main pass's noise, from slots2.y (ao_stable.h DecodeShift): the phase m (0 to 12) of a lattice of 13 frames,
// (m / 13, (8 m mod 13) / 13), when bit 30 is set: 13 evenly spaced rotations and step offsets that any 13 consecutive frames visit
// once each (the history of 12 frames averages all but one of them); else the first version's frame number and the additive
// recurrence of the R2 sequence (1/g and 1/g^2 of the plastic number g), which leaves gaps of 0.23 of the rotation in 12 frames
// (mcla_gpu_ao_stable false). The frame number wraps at 1024, small enough for the product to keep its fraction in a float.
static const uint kAoNoiseLatticeFlag = 1u << 30;
float2 AoNoiseShift() {
  const uint code = g_push.slots2.y;
  if ((code & kAoNoiseLatticeFlag) != 0u) {
    const uint m = code & 0xFFFu;
    return float2(float(m), float((m * 8u) % 13u)) * (1.0f / 13.0f);
  }
  return float(code & 1023u) * float2(0.75487766624669f, 0.56984029099806f);
}

// The contact shadows' filter (the denoise pass with flag bit 25): the 3x3 bilateral of AoBilateral
// with a third weight, the difference of the visibility from the pixel's own, so a neighbour that
// differs by more than a few tenths is not averaged in. The noise of the ray's start goes (it is a
// few hundredths of the range, a few tenths in the fade at the ray's end), a shadow's edge, a step
// of the whole range, stays: the two plane-only passes of the first version blurred every edge by
// about two pixels at 1280x720 and the same share of a pixel at any scale. The plane tolerance is
// a few footprints (the world size of one pixel at that distance) so that a thin occluder is not
// part of the surface behind it. The constants are contact_trace.h's.
static const float kEdgeRangeSigma = 0.2f;
static const float kEdgeSpatialSigma = 0.9f;
static const float kEdgePlanePixels = 4.0f;
static const float kEdgePlaneFloor = 0.01f;
// THE MARK (contact_trace.h "the vehicle march's stipple"): a vehicle pixel that marched its short ray stores its visibility v as
// v - kVehicleMarkOffset, a value in -2 to -1 (the others store 0 to 1). Between two marked pixels the visibility's weight is 1: the noise
// of the march's start is in both values, and the average of the 3 x 3 is the smooth answer the noise stands for. The filter's output is a
// plain visibility. Only ao_contact_ps writes a marked value and only the two filters below read the image.
static const float kVehicleMarkOffset = 2.0f;
bool AoIsMarked(float stored) { return stored < -0.5f; }
float AoUnmarked(float stored) { return AoIsMarked(stored) ? stored + kVehicleMarkOffset : stored; }
float AoBilateralEdge(uint vis_slot, uint depth_slot, int2 pixel, int2 isize, float tc, float3 pc,
                      float3 normal) {
  const float2 size = float2(isize);
  const float footprint = 2.0f * g_push.lens.y / size.y * tc;
  const float plane_sigma = kEdgePlaneFloor + kEdgePlanePixels * footprint;
  const float centre_stored = g_textures[BindlessTexture2DIndex(vis_slot)].Load(int3(pixel, 0)).x;
  const bool centre_marked = AoIsMarked(centre_stored);
  const float centre = AoUnmarked(centre_stored);
  float sum = centre;
  float weights = 1.0f;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx == 0 && dy == 0) {
        continue;
      }
      const int2 q = clamp(pixel + int2(dx, dy), int2(0, 0), isize - 1);
      const float tq = AoLoadLinear(depth_slot, q);
      const float3 pq = AoViewPos(float2(q) + 0.5f, size, tq);
      const float off_plane = dot(normal, pq - pc) / plane_sigma;
      const float w_depth = exp(-0.5f * off_plane * off_plane);
      const float w_space =
          exp(-0.5f * float(dx * dx + dy * dy) / (kEdgeSpatialSigma * kEdgeSpatialSigma));
      const float stored = g_textures[BindlessTexture2DIndex(vis_slot)].Load(int3(q, 0)).x;
      const bool marked = AoIsMarked(stored);
      const float value = AoUnmarked(stored);
      const float off_range = (centre_marked && marked) ? 0.0f : (value - centre) / kEdgeRangeSigma;
      const float w = w_depth * w_space * exp(-0.5f * off_range * off_range);
      sum += value * w;
      weights += w;
    }
  }
  return sum / weights;
}

// AoBilateralEdge for a caller that has the four neighbours' linear depths already (the apply pass reads them
// for its normal): `cross_depth` is (left, right, top, bottom), each at the position clamped into the image as
// the caller's own read does, and `isize` the visibility image's size (the depth image's: the same). The same
// weights in the same order: keep the two in step. The plane test needs the other four neighbours' depths,
// which are read from `depth_slot` here.
float AoBilateralEdgeFolded(uint vis_slot, uint depth_slot, int2 pixel, int2 isize, float tc, float3 pc,
                            float3 normal, float4 cross_depth) {
  const float2 size = float2(isize);
  const float footprint = 2.0f * g_push.lens.y / size.y * tc;
  const float plane_sigma = kEdgePlaneFloor + kEdgePlanePixels * footprint;
  const float centre_stored = g_textures[BindlessTexture2DIndex(vis_slot)].Load(int3(pixel, 0)).x;
  const bool centre_marked = AoIsMarked(centre_stored);
  const float centre = AoUnmarked(centre_stored);
  float sum = centre;
  float weights = 1.0f;
  [unroll] for (int dy = -1; dy <= 1; ++dy) {
    [unroll] for (int dx = -1; dx <= 1; ++dx) {
      if (dx == 0 && dy == 0) {
        continue;
      }
      const int2 q = clamp(pixel + int2(dx, dy), int2(0, 0), isize - 1);
      float tq;
      if (dy == 0) {
        tq = dx < 0 ? cross_depth.x : cross_depth.y;
      } else if (dx == 0) {
        tq = dy < 0 ? cross_depth.z : cross_depth.w;
      } else {
        tq = AoLoadLinear(depth_slot, q);
      }
      const float3 pq = AoViewPos(float2(q) + 0.5f, size, tq);
      const float off_plane = dot(normal, pq - pc) / plane_sigma;
      const float w_depth = exp(-0.5f * off_plane * off_plane);
      const float w_space =
          exp(-0.5f * float(dx * dx + dy * dy) / (kEdgeSpatialSigma * kEdgeSpatialSigma));
      const float stored = g_textures[BindlessTexture2DIndex(vis_slot)].Load(int3(q, 0)).x;
      const bool marked = AoIsMarked(stored);
      const float value = AoUnmarked(stored);
      const float off_range = (centre_marked && marked) ? 0.0f : (value - centre) / kEdgeRangeSigma;
      const float w = w_depth * w_space * exp(-0.5f * off_range * off_range);
      sum += value * w;
      weights += w;
    }
  }
  return sum / weights;
}

// The bilateral blur of the visibility image `vis_slot` at `pixel` (radius 1: 3x3, radius 2: 5x5),
// for a pixel of linear depth `tc`, view position `pc` and normal `normal`. A neighbour counts by
// its distance in pixels and by how far it is from the surface plane the pixel is on (its position
// against the pixel's tangent plane), so the blur does not run across a depth edge or round a
// corner, and a surface seen at a grazing angle, whose neighbours differ a lot in depth but lie in
// one plane, is blurred like any other. The pixel itself is always in the sum with weight 1: no
// division by zero, and a pixel with no neighbour on its plane keeps its own value. Used by the
// denoise pass and by the temporal pass for the pixels that have no history.
//
// The two weights are exp(-0.5 a) and exp(-0.5 b): their product is exp(-0.5 (a + b)), one exponential for the tap
// instead of two (a tap's weight is the same to a rounding error; the radius 3 blur's 49 taps make 49 exponentials,
// not 98), and the reciprocals of the two sigmas are made once for the pass, not by a division in every tap.
float AoBilateral(uint vis_slot, uint depth_slot, int2 pixel, int2 isize, float tc, float3 pc,
                  float3 normal, int radius) {
  const float2 size = float2(isize);
  const float2 clip_scale = 2.0f / size;
  // How far from the plane a neighbour may be and still be this surface: a share of the distance.
  const float plane_sigma = 0.012f * tc + 0.02f;
  const float inv_plane_sigma = 1.0f / plane_sigma;
  const float spatial_sigma = AoBlurSigma(radius);
  const float inv_spatial_sq = 1.0f / (spatial_sigma * spatial_sigma);
  float sum = 0.0f;
  float weights = 0.0f;
  for (int dy = -radius; dy <= radius; ++dy) {
    for (int dx = -radius; dx <= radius; ++dx) {
      const int2 q = clamp(pixel + int2(dx, dy), int2(0, 0), isize - 1);
      const float tq = AoLoadLinear(depth_slot, q);
      const float3 pq = AoViewPosInv(float2(q) + 0.5f, clip_scale, tq);
      const float off_plane = dot(normal, pq - pc) * inv_plane_sigma;
      const float w = exp2(kAoNegHalfLog2e * (off_plane * off_plane + float(dx * dx + dy * dy) * inv_spatial_sq));
      sum += g_textures[BindlessTexture2DIndex(vis_slot)].Load(int3(q, 0)).x * w;
      weights += w;
    }
  }
  return sum / max(weights, 1e-8f);
}

#if AO_GI
// AoBilateral over the four channels of the image `src_slot` (RGBA16F: the visibility and the bounce
// light): the same weights, the same radius, each channel the weighted mean. Used by the test's denoise
// pass and by its accumulation pass for the pixels that have no history.
float4 AoBilateral4(uint src_slot, uint depth_slot, int2 pixel, int2 isize, float tc, float3 pc,
                    float3 normal, int radius) {
  const float2 size = float2(isize);
  const float2 clip_scale = 2.0f / size;
  const float plane_sigma = 0.012f * tc + 0.02f;
  const float inv_plane_sigma = 1.0f / plane_sigma;
  const float spatial_sigma = AoBlurSigma(radius);
  const float inv_spatial_sq = 1.0f / (spatial_sigma * spatial_sigma);
  float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
  float weights = 0.0f;
  for (int dy = -radius; dy <= radius; ++dy) {
    for (int dx = -radius; dx <= radius; ++dx) {
      const int2 q = clamp(pixel + int2(dx, dy), int2(0, 0), isize - 1);
      const float tq = AoLoadLinear(depth_slot, q);
      const float3 pq = AoViewPosInv(float2(q) + 0.5f, clip_scale, tq);
      const float off_plane = dot(normal, pq - pc) * inv_plane_sigma;
      const float w = exp2(kAoNegHalfLog2e * (off_plane * off_plane + float(dx * dx + dy * dy) * inv_spatial_sq));
      sum += g_textures[BindlessTexture2DIndex(src_slot)].Load(int3(q, 0)) * w;
      weights += w;
    }
  }
  return sum / max(weights, 1e-8f);
}
#endif  // AO_GI

#endif  // MCLA_GPU_AO_COMMON_HLSLI
