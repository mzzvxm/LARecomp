// Bend Studio screen-space shadow dispatch. The caller clears the output to
// fully lit before dispatching: early-out leaves sky pixels untouched.
#ifndef BEND_SAMPLE_COUNT
#define BEND_SAMPLE_COUNT 60
#endif
#define WAVE_SIZE 64
#define SAMPLE_COUNT BEND_SAMPLE_COUNT
#define HARD_SHADOW_SAMPLES 4
#define FADE_OUT_SAMPLES 8
#include "bend-sss/bend_sss_gpu_modified.h"

Texture2D<float> g_depth : register(t0, space0);
SamplerState g_border : register(s1, space0);
#ifdef __spirv__
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint> g_shadow : register(u2, space0);

struct BendPush {
  float4 light;
  int2 wave_offset;
  float2 inverse_size;
  float thickness;
  float bilinear_threshold;
  float contrast;
  uint debug_view;
};
#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<BendPush> g_push;
#else
ConstantBuffer<BendPush> g_push : register(b0, space1);
#endif

[numthreads(WAVE_SIZE, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  // Bend's radial projection has no ray through the pixel containing an
  // on-screen light. The prepare pass has already cleared it to lit;
  // this atomic minimum preserves that value.
  if ((g_push.debug_view & 0x80000000u) != 0u && all(group == 0u) && lane == 0u) {
    int2 pixel = int2(floor(g_push.light.xy));
    int2 size = int2(round(1.0 / g_push.inverse_size));
    if (all(pixel >= 0) && all(pixel < size)) InterlockedMin(g_shadow[pixel], asuint(1.0));
  }
  DispatchParameters p;
  p.SetDefaults();
  p.SurfaceThickness = g_push.thickness;
  p.BilinearThreshold = g_push.bilinear_threshold;
  p.ShadowContrast = g_push.contrast;
  p.BilinearSamplingOffsetMode = (g_push.debug_view & 0x100u) != 0u;
  p.IgnoreEdgePixels = (g_push.debug_view & 0x200u) != 0u;
  p.UsePrecisionOffset = (g_push.debug_view & 0x400u) != 0u;
  p.DebugOutputEdgeMask = (g_push.debug_view & 0xffu) == 1;
  p.DebugOutputWaveIndex = (g_push.debug_view & 0xffu) == 2;
  p.UseEarlyOut = true;
  p.DepthBounds = float2(0.0, 2.0);  // Skip the far-depth sky, including the near plane in the pass.
  p.LightCoordinate = g_push.light;
  p.WaveOffset = g_push.wave_offset;
  p.FarDepthValue = 0.0;
  p.NearDepthValue = 1.0;
#ifdef BEND_TEST_SWAP_DEPTH
  p.FarDepthValue = 1.0;
  p.NearDepthValue = 0.0;
#endif
  p.InvDepthTextureSize = g_push.inverse_size;
  p.DepthTexture = g_depth;
  p.OutputTexture = g_shadow;
  p.PointBorderSampler = g_border;
  WriteScreenSpaceShadow(p, group, lane);
}
