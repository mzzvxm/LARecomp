// MCLA GPU renderer -- car self-reflections, the history pass (car_selfrefl.h).
//
// Run at the game's mid-scene depth copy, when the scene's opaque draws and the car are all in the colour target. One pixel
// of the image (the picture's size over the push's divisor, 1 or 2; R16G16B16A16_FLOAT) is
//
//   rgb  the scene colour of a vehicle's pixel: the mean over the host samples of the target (a multisampled scene:
//        Texture2DMS), clamped to what a half float keeps, a NaN counted as black, in the target's own units (the shaders'
//        output times 2^exp_bias); 0 for everything else
//   a    the view-space distance of the pixel when the depth target's stencil ID says a vehicle (the byte >> 2, 1 to 23, of
//        the guest's sample 0), else 0: the paint variant treats a > 0 as a car pixel it may hit and reads the rest as
//        nothing. The distance is the lens' linearisation of the stored depth (1 near, 0 far), the formula of
//        ao_common.hlsli AoLinearDepth, with the lens the push gives.
//
// Only a vehicle's pixel has anything the paint reads (the ray's hit test reads the distance, the hit's colour is read at a
// vehicle's pixel), so the stencil is read first and the depth and the colour's samples only where it says a vehicle: a
// car is a tenth of the picture or less, and the pass reads one value of the other nine tenths instead of all of them. At a
// divisor of 2 one pixel of the image stands for the pixel at the lower right of its 2x2 block (the image is a quarter of
// the size: the reflection of the car's own body is blurred by the paint's noise anyway).
//
// The planes are the EDRAM depth target's (depth and stencil views) and the main colour target's, read as textures.
//
// THE MARK MODE (RT-PARKED-PAINT, car_rt_parked_paint_rules.h; push slots2.y = 1): a PARKED car writes no vehicle stencil ID, so the pass above leaves its pixels at 0. One more draw per parked car, with the
// car's rectangle as the scissor and its box's view distance range (slots2.z near, slots2.w far, float bits) in the push, marks the texels of the rectangle that the stencil gives no ID (0: the world: a vehicle's
// own pixel is left as the first draw made it) and whose view distance is inside the range: rgb the scene colour as above, a the NEGATED distance. Any other texel is DISCARDED (the image keeps what the
// first draw wrote). Every reader that asks `a > 0` for a vehicle's pixel ignores a mark; the ray traced passes read abs(a) (car_rt_refl_common.hlsli HistoryDistance).
//
// Three compilations (CAR_HISTORY_MS): 0 plain planes, 1 multisampled planes, 2 multisampled depth and stencil planes with the colour read from one single sample image of the picture's size
// (slots.y is that image's slot: the shared screen products' colour_post, which already holds the mean of the host samples, clamped as below; the same bytes as variant 1 would make).

#include "host_pass_common.hlsli"

#ifndef CAR_HISTORY_MS
#define CAR_HISTORY_MS 0
#endif

struct CarHistoryPush {
  // x the main depth plane's bindless slot, y the main colour plane's, z the depth target's stencil plane's
  // (0xFFFFFFFF: none, the image then has no car pixels), w the host samples of the planes (1: plain textures)
  uint4 slots;
  // x the host sample that is the guest's sample 0; y 1 for a mark draw (the mode above), z and w the mark's near and far view distance as float bits
  uint4 slots2;
  // xy the picture in host pixels, z the divisor, w 1 if the target was cleared this frame
  float4 sizes;
  // the projection's rows P22, P23, P32, P33 (view space to clip, row vectors, the camera looking down -z)
  float4 lin;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<CarHistoryPush> g_push;
#else
ConstantBuffer<CarHistoryPush> g_push : register(b0, space4);
#endif

static const uint kNoSlot = 0xFFFFFFFFu;
static const uint kFirstVehicleId = 1u;
static const uint kLastVehicleId = 23u;
// The largest distance a half float keeps with room, and the largest colour.
static const float kMaxDistance = 60000.0f;
static const float kMaxColour = 60000.0f;

// A colour a half float image keeps, held the same way on both APIs: not negative, at most kMaxColour, and a NaN (any sign or payload) black. The NaN is decided by the bits and the clamp only sees
// numbers: min(max(NaN, 0), x) is 0 on D3D12 (the DXIL max returns the other operand) but SPIR-V's FMax / FMin leave which operand a NaN gives open, so Vulkan must not lean on it.
float HeldChannel(float v) {
  return ((asuint(v) & 0x7FFFFFFFu) <= 0x7F800000u) ? min(max(v, 0.0f), kMaxColour) : 0.0f;
}
float3 HeldColour(float3 colour) {
  return float3(HeldChannel(colour.x), HeldChannel(colour.y), HeldChannel(colour.z));
}

// The distance along the view direction of a stored depth; 0 for the sky and for anything the linearisation cannot place.
float LinearDistance(float stored) {
  const float ndc = 1.0f - saturate(stored);
  const float num = g_push.lin.z - ndc * g_push.lin.w;
  const float den = g_push.lin.x - ndc * g_push.lin.y;
  const float t = num / den;
  return (stored > 0.0f && den != 0.0f && t > 0.0f && t < kMaxDistance) ? t : 0.0f;
}

// The depth plane's value at the pixel (the guest's sample 0 of a multisampled plane).
float ReadStored(int2 p) {
#if CAR_HISTORY_MS == 2
  return g_textures_ms[BindlessTextureMSIndex(g_push.slots.x)].Load(p, g_push.slots2.x).r;
#elif CAR_HISTORY_MS
  return g_textures_ms[BindlessTextureMSIndex(g_push.slots.x)].Load(p, g_push.slots2.x).r;
#else
  return g_textures[BindlessTexture2DIndex(g_push.slots.x)].Load(int3(p, 0)).r;
#endif
}

// The scene colour at the pixel: the mean over the host samples of the target (a multisampled scene), or the one image's texel.
float3 ReadColour(int2 p) {
#if CAR_HISTORY_MS == 2
  // The depth and stencil planes are multisampled, the colour is the shared screen products' colour_post at the picture's size (screen_shared.h; hlsl/screen_colour_ps.hlsl made it with the
  // loop below, in the same order): one load of the pixel.
  return g_textures[BindlessTexture2DIndex(g_push.slots.y)].Load(int3(p, 0)).rgb;
#elif CAR_HISTORY_MS
  const uint samples = max(g_push.slots.w, 1u);
  float3 sum = float3(0.0f, 0.0f, 0.0f);
  [loop] for (uint s = 0u; s < samples; ++s) {
    sum += g_textures_ms[BindlessTextureMSIndex(g_push.slots.y)].Load(p, s).rgb;
  }
  return sum / float(samples);
#else
  return g_textures[BindlessTexture2DIndex(g_push.slots.y)].Load(int3(p, 0)).rgb;
#endif
}

int2 SourcePixel(float2 position) {
  const float divisor = max(g_push.sizes.z, 1.0f);
  return min(int2(position * divisor), int2(g_push.sizes.xy) - 1);
}

uint VehicleId(int2 p) {
  uint id = 0u;
  if (g_push.slots.z != kNoSlot) {
#if CAR_HISTORY_MS
    id = StencilOf(g_utextures_ms[BindlessUintTextureMSIndex(g_push.slots.z)].Load(p, g_push.slots2.x)) >> 2;
#else
    id = StencilOf(g_utextures[BindlessUintTexture2DIndex(g_push.slots.z)].Load(int3(p, 0))) >> 2;
#endif
  }
  return id;
}

float4 HistoryValue(int2 p) {
  return float4(HeldColour(ReadColour(p)), LinearDistance(ReadStored(p)));
}

#ifdef CAR_HISTORY_COMPUTE
// One 16x16 workgroup owns one tile. The exact stencil sample covers hand and
// interior pixels even if the RT mesh or its projected bounds are incomplete.
#ifdef __spirv__
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> g_history : register(u0, space4);
#ifdef __spirv__
[[vk::image_format("r32f")]]
#endif
RWTexture2D<float> g_tiles : register(u1, space4);
groupshared uint active_tile;
groupshared bool write_previous_tile;

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  if (lane == 0u) {
    active_tile = 0u;
    write_previous_tile = true;
    if (g_push.slots2.y == 0u) write_previous_tile = g_tiles[group.xy] != 0.0f;
  }
  GroupMemoryBarrierWithGroupSync();

  const bool inside = all(id.xy < g_push.slots2.zw);
  const int2 p = SourcePixel(float2(id.xy) + 0.5f);
  const uint stencil = inside ? VehicleId(p) : 0u;
  const bool vehicle = stencil >= kFirstVehicleId && stencil <= kLastVehicleId;
  if (vehicle) InterlockedOr(active_tile, 1u);
  GroupMemoryBarrierWithGroupSync();

  if (lane == 0u) g_tiles[group.xy] = float(active_tile);
  if (inside && (write_previous_tile || active_tile != 0u)) {
    g_history[id.xy] = vehicle ? HistoryValue(p) : 0.0f;
  }
}
#else
float4 main(float4 position : SV_Position) : SV_Target {
  if (g_push.slots2.y == 2u) return 0.0f;  // Clear the previous parked-car rectangles.

  const int2 p = SourcePixel(position.xy);
  const uint id = VehicleId(p);
  if (g_push.slots2.y == 1u) {
    // the mark draw (RT-PARKED-PAINT): the world's texels of a parked car's rectangle that are at the car's distance; no stencil plane, no mark. The depth is read first and the colour only for a texel that is marked
    // (the multisampled colour is a loop over the samples).
    if (id != 0u || g_push.slots.z == kNoSlot) {
      discard;
    }
    const float t = LinearDistance(ReadStored(p));
    if (!(t > 0.0f && t >= asfloat(g_push.slots2.z) && t <= asfloat(g_push.slots2.w))) {
      discard;
    }
    return float4(HeldColour(ReadColour(p)), -t);
  }
  if (id < kFirstVehicleId || id > kLastVehicleId) {
    if (g_push.sizes.w != 0.0f) {
      discard;
    }
    return float4(0.0f, 0.0f, 0.0f, 0.0f);  // not a vehicle: nothing the paint reads
  }
  return HistoryValue(p);
}
#endif
