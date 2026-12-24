// MCLA GPU renderer -- the depth frame generation reads (temporal_mv.h): the kept depth, with the
// vehicles that stay on the screen nearer (temporal_mv_rules.hlsli FrameGenerationDepth).

#include "bindless_slots.hlsli"

#include "temporal_common.hlsli"
#include "temporal_mv_rules.hlsli"

struct FgDepthPush {
  uint depth;    // slot: this frame's kept depth
  uint motion;   // slot: this frame's vectors
  uint stencil;  // stencil reference (temporal_common.hlsli)
  float guard;       // render pixels (temporal_mv_rules.hlsli)
  float near_plane;  // the camera's near distance, metres
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<FgDepthPush> g_push;
#else
ConstantBuffer<FgDepthPush> g_push : register(b0, space4);
#endif

float main(float4 position : SV_Position) : SV_Target {
  const int3 at = int3(int2(position.xy), 0);
  const float depth = g_textures[BindlessTexture2DIndex(g_push.depth & 0x7FFFFFFFu)].Load(at).x;
  const float2 mv = g_textures[BindlessTexture2DIndex(g_push.motion & 0x7FFFFFFFu)].Load(at).xy;
  return FrameGenerationDepth(depth, VehicleId(g_push.stencil, at) != 0u, mv.x, mv.y, g_push.guard,
                              g_push.near_plane);
}
