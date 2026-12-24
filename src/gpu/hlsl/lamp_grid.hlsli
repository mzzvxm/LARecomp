// The game's own street lamp grid, as its night shaders (PSMultiLight) read it, for the pass that takes a lamp's shadowed share away (local_light_ps.hlsl).
//
// The game lights a pixel with four lamps at most: the ones the index grid holds for the pixel's cell. A lamp that is not among them added nothing there, so nothing may be taken away for
// it; a lamp that is among them added  albedo x colour x saturate(I / d^2) x saturate(cos x scale + bias) x saturate(N.L) x ShaderGlobals.w x gPropNFLColor.w  (colour and I from ColorT1, the
// cone's scale and bias from the position texture's z and w), and that is the most that may be taken away.
//
// THE SEAMS. The including shader DEFINES, anywhere after the include:
//     float4 LgFetch(uint slot, float2 uv);    the point sample of the texture in that bindless slot
// src/gpu/lamp_shadows_test.cpp compiles THIS FILE as C++ (hlsl_shim.h), so the text keeps to the subset both languages read.

#ifndef MCLA_LAMP_GRID_HLSLI
#define MCLA_LAMP_GRID_HLSLI

// local_lights_rules.h GpuLampGrid (64 bytes).
struct LgGrid {
  uint index1;     // LightIndexGridSampler1: two lamps' places (xy, zw)
  uint index2;     // LightIndexGridSampler2: two more (xy, zw)
  uint position;   // PositionSampler: x, z of the lamp, the cone's scale and bias
  uint color1;     // ColorT1Sampler: rgb, w = I / 256
  uint color2;     // ColorT2Sampler: w = the height, packed
  uint valid;
  float height_scale;  // PositionScale.y
  float height_bias;   // PositionBias.y
  float4 cell;     // LightSortScaleBias: uv = world.xz * xy + zw
  float fill;      // gPropNFLColor.w
  float pad0;
  float pad1;
  float pad2;
};

struct LgLamp {
  float3 colour;
  float intensity;
  float cone_scale;
  float cone_bias;
  float found;
};

float4 LgFetch(uint slot, float2 uv);

// How far a grid entry's x or z may be from the lamp's own `v`. The grid holds them as half floats, whose step is a metre below 2048 and two from there on.
float LgReach(float v) {
  return abs(v) >= 2048.0f ? 2.0f : 1.0f;
}

// The grid's entry at `uv` if it is the lamp at `lamp` (x and z within LgReach; the height is packed in 8 bits).
LgLamp LgTry(LgGrid g, float2 uv, float3 lamp, LgLamp found) {
  float4 p = LgFetch(g.position, uv);
  float4 c2 = LgFetch(g.color2, uv);
  float height = c2.w * g.height_scale + g.height_bias;
  if (abs(p.x - lamp.x) < LgReach(lamp.x) && abs(p.y - lamp.z) < LgReach(lamp.z) && abs(height - lamp.y) < 2.0f) {
    float4 c1 = LgFetch(g.color1, uv);
    found.colour = float3(c1.x, c1.y, c1.z);
    found.intensity = c1.w * 256.0f;
    found.cone_scale = p.z;
    found.cone_bias = p.w;
    found.found = 1.0f;
  }
  return found;
}

LgLamp LgFind(LgGrid g, float3 world, float3 lamp) {
  LgLamp found;
  found.colour = float3(0.0f, 0.0f, 0.0f);
  found.intensity = 0.0f;
  found.cone_scale = 0.0f;
  found.cone_bias = 0.0f;
  found.found = 0.0f;
  if (g.valid == 0u) {
    return found;
  }
  float2 uv = float2(world.x * g.cell.x + g.cell.z, world.z * g.cell.y + g.cell.w);
  float4 a = LgFetch(g.index1, uv);
  float4 b = LgFetch(g.index2, uv);
  found = LgTry(g, float2(a.x, a.y), lamp, found);
  found = LgTry(g, float2(a.z, a.w), lamp, found);
  found = LgTry(g, float2(b.x, b.y), lamp, found);
  found = LgTry(g, float2(b.z, b.w), lamp, found);
  return found;
}

// What the game added for that lamp on a surface of albedo 1 at `world` with the normal `n`; `dir` is the lamp's axis, `night` ShaderGlobals.w. 0 for a lamp the cell does not hold.
float3 LgTerm(LgGrid g, LgLamp l, float3 world, float3 n, float3 lamp, float3 dir, float night) {
  float3 to = float3(lamp.x - world.x, lamp.y - world.y, lamp.z - world.z);
  float d2 = dot(to, to);
  if (!(l.found > 0.0f) || !(d2 > 1.0e-6f)) {
    return float3(0.0f, 0.0f, 0.0f);
  }
  float inv = rsqrt(d2);
  float3 lv = to * inv;
  float falloff = saturate(l.intensity * inv * inv);
  float cone = saturate(-dot(lv, dir) * l.cone_scale + l.cone_bias);
  float facing = saturate(dot(n, lv));
  return l.colour * (falloff * cone * facing * night * g.fill);
}

#endif  // MCLA_LAMP_GRID_HLSLI
