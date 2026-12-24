// MCLA GPU renderer -- post-cloud / post-mirror window raindrop replay, vertex stage (glass_rain.h).
//
// Replays the player's xCarGlass (PS_GlassFront / PS_InteriorGlass) triangles after VolumetricClouds,
// Volumetrics, and MirrorOverlay so window raindrops always render strictly in front of volumetric
// clouds and side-view mirrors while still depth-testing cleanly against the car's A-pillars,
// dashboard, and steering wheel.

#ifdef __spirv__
struct DrawAddress { uint64_t address; };
[[vk::push_constant]] ConstantBuffer<DrawAddress> g_address;
#endif

struct GlassRainDraw {
  float4 clip_row0;
  float4 clip_row1;
  float4 clip_row2;
  float4 clip_row3;
  float4 world_row0;
  float4 world_row1;
  float4 world_row2;
  float4 obj_row0;
  float4 obj_row1;
  float4 obj_row2;
  float4 cam_pos;   // xyz = camera world pos, w = invColorExpBias
  float4 sun;       // xyz = active light dir, w = ggx_strength
  float4 light;     // xyz = active linear light radiance, w = gtr_gamma
  float4 rain0;     // x = rain_amount, y = rain_time_s, z = rain_running, w = rain_window_bump
  float4 rain1;     // x = rain_size, y = rain_window_density, z = is_interior, w = debug_view
  float4 pt0_pos;   // xyz = dynamic point light 0 pos, w = invRange
  float4 pt0_col;   // xyz = dynamic point light 0 radiance, w = unused
  float4 pt1_pos;   // xyz = dynamic point light 1 pos, w = invRange
  float4 pt1_col;   // xyz = dynamic point light 1 radiance, w = unused
};

#ifdef __spirv__
#define g_draw vk::RawBufferLoad<GlassRainDraw>(g_address.address, 16)
#else
ConstantBuffer<GlassRainDraw> g_draw : register(b0, space4);
#endif

struct VsInput {
  [[vk::location(0)]] float3 position : POSITION;
};

struct GlassRainVaryings {
  float4 position : SV_Position;
  float3 world_pos : TEXCOORD0;
  float3 obj_pos : TEXCOORD1;
};

GlassRainVaryings main(VsInput input) {
  const GlassRainDraw d = g_draw;
  const float4 p = float4(input.position, 1.0f);

  GlassRainVaryings o;
  float4 clipPos = float4(
      dot(p, d.clip_row0),
      dot(p, d.clip_row1),
      dot(p, d.clip_row2),
      dot(p, d.clip_row3));
  // Tiny reverse-Z pull toward camera (~0.002 mm) prevents 1-ULP z-fighting against depth-writing glass
  // without ever piercing A-pillars, steering wheel, dashboard, or interior cabin mirror.
  clipPos.z += 1.0e-5f * clipPos.w;
  o.position = clipPos;
  o.world_pos = float3(
      dot(p, d.world_row0),
      dot(p, d.world_row1),
      dot(p, d.world_row2));
  // Raw vertex position is in exact car-body model space (matches inv(cm.model) * worldPos),
  // so raindrops stay 100% locked to the car windows and flow strictly downward regardless of car motion.
  o.obj_pos = input.position;
  return o;
}
