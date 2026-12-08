// MCLA GPU renderer -- FSR1 RCAS, the present's sharpening pass (present.h).
//
// AMD FidelityFX Super Resolution 1.0, Robust Contrast Adaptive Sharpening, in
// FP32 (thirdparty/ffx-fsr1, MIT, Copyright (c) 2021 Advanced Micro Devices).
// The integration follows Xenia's guest_output_ffx_fsr_rcas.xesli (Copyright
// 2022 Ben Vanik, BSD-3-Clause): 1:1, the output may sit at an offset in its
// target (the letterbox), the sharpness arrives already as FsrRcasCon makes it
// (2^-stops). Taps outside the input are clamped to its edge, so the border
// pixels sharpen against themselves rather than against zeros.

// RCAS_HDR (fsr_rcas_hdr_ps): the target is an HDR10 swap chain; the sharpened SDR code values
// end with hdr_output.hlsli's HdrFromSdr, with the levels in the push constants.
//
// `dither_lsb` (push constant): one code of the back buffer, when this pass writes it (the last
// pass of FSR1's chain): output_dither.hlsli's dither in the back buffer's encoding, after the PQ
// encode with HDR10. 0 when it writes an intermediate image.

#include "host_pass_common.hlsli"
#include "output_dither.hlsli"
#if RCAS_HDR
#include "hdr_output.hlsli"
#endif

struct RcasPush {
  uint source;         // the input image, a bindless 2D slot, the output's size
  float sharpness;     // 2^-stops
  int2 output_offset;  // target pixel of the input's (0, 0)
  int2 input_max;      // input size - 1
  float hdr_white;     // RCAS_HDR only (hdr.h HdrLevels): SDR white in nits
  float hdr_peak;
  float hdr_knee;
  uint hdr_flags;
  float dither_lsb;    // one code of the back buffer in its encoding (1/255, HDR10 1/1023); 0: none
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<RcasPush> g_push;
#else
ConstantBuffer<RcasPush> g_push : register(b0, space4);
#endif

#define A_GPU 1
#define A_HLSL 1
#include "ffx-fsr1/ffx_a.h"
#define FSR_RCAS_F 1
AF4 FsrRcasLoadF(ASU2 p) {
  return AF4(g_textures[BindlessTexture2DIndex(g_push.source)].Load(int3(clamp(int2(p), int2(0, 0), g_push.input_max),
                                                 0)).rgb,
             1.0f);
}
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}
#include "ffx-fsr1/ffx_fsr1.h"

float4 main(float4 position : SV_Position) : SV_Target {
  const uint2 pixel = uint2(int2(position.xy) - g_push.output_offset);
#if RCAS_HDR
  if ((g_push.hdr_flags & 2u) != 0u) {
    // The HDR test pattern (hdr_flags bit 1) instead of the picture, as present_ps.hlsl Finish
    // draws it: over the picture's area. This pass is 1:1, so its input is the size of the
    // letterbox the picture is fitted into.
    HdrLevels pattern_levels;
    pattern_levels.white = g_push.hdr_white;
    pattern_levels.peak = g_push.hdr_peak;
    pattern_levels.knee = g_push.hdr_knee;
    pattern_levels.flags = g_push.hdr_flags;
    return float4(HdrTestPattern((float2(pixel) + 0.5f) / float2(g_push.input_max + 1),
                                 pattern_levels),
                  1.0f);
  }
#endif
  // FsrRcasCon: con[0] the sharpness; con[1] (packed halves) is for the FP16
  // path only.
  const uint4 con = uint4(asuint(g_push.sharpness), 0u, 0u, 0u);
  AF3 color;
  FsrRcasF(color.r, color.g, color.b, pixel, con);
#if RCAS_HDR
  HdrLevels levels;
  levels.white = g_push.hdr_white;
  levels.peak = g_push.hdr_peak;
  levels.knee = g_push.hdr_knee;
  levels.flags = g_push.hdr_flags;
  return float4(OutputDither(HdrFromSdr(color, levels), float2(pixel), g_push.dither_lsb), 1.0f);
#else
  return float4(OutputDither(color, float2(pixel), g_push.dither_lsb), 1.0f);
#endif
}
