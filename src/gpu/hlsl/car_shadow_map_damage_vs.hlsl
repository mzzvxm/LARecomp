// MCLA GPU renderer -- the player car's sun shadow map, the vertex shader of a dented part (car_shadow_map.h).
//
// car_shadow_map_vs.hlsl with the game's own dent in front of it (car_shadow_map_rules.h "the dents"): the damage texture is
// looked up by the direction from the car's origin to the vertex's rest position, and the vertex is pushed towards the damage
// centre by the texture's two channels times the depth. Parts without a dent keep the other shader.
//
// The push block, 116 bytes (within the 128 both APIs promise): the clip matrix and the rest matrix by columns (clip w is 1,
// the view being orthographic), the centre (w: the depth) and the two bindless slots.

#include "bindless_slots.hlsli"

struct DamagedShadowPush {
  float4 clip[3];
  float4 rest[3];
  float4 centre;
  uint slots;  // the damage texture | its sampler << 16
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<DamagedShadowPush> g_push;
#else
ConstantBuffer<DamagedShadowPush> g_push : register(b0, space2);
#endif

Texture2D<float4> g_textures[] : register(t0, space0);
SamplerState g_samplers[] : register(s0, space1);

struct VsInput {
  [[vk::location(0)]] float3 position : POSITION;
};

float4 main(VsInput input) : SV_Position {
  float3 position = input.position;
  const float4 p = float4(position, 1.0f);
  const float3 rest = float3(dot(p, g_push.rest[0]), dot(p, g_push.rest[1]), dot(p, g_push.rest[2]));
  const float2 uv = rest.xz * rsqrt(max(dot(rest, rest), 1e-20f)) * 0.5f + 0.5f;
  const float2 dent = g_textures[BindlessTexture2DIndex(g_push.slots & 0xFFFFu)].SampleLevel(g_samplers[BindlessSamplerIndex(g_push.slots >> 16)], uv, 0.0f).xy;
  const float3 inward = g_push.centre.xyz - rest;
  position += inward * rsqrt(max(dot(inward, inward), 1e-20f)) * (dent.x * dent.y * g_push.centre.w);
  // The same operations in the same order as car_shadow_map_vs.hlsl, so a part whose texture holds no dent lands on the same
  // values.
  const float4 x = float4(g_push.clip[0].x, g_push.clip[1].x, g_push.clip[2].x, 0.0f);
  const float4 y = float4(g_push.clip[0].y, g_push.clip[1].y, g_push.clip[2].y, 0.0f);
  const float4 z = float4(g_push.clip[0].z, g_push.clip[1].z, g_push.clip[2].z, 0.0f);
  const float4 t = float4(g_push.clip[0].w, g_push.clip[1].w, g_push.clip[2].w, 1.0f);
  return position.x * x + position.y * y + position.z * z + t;
}
