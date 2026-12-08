// MCLA GPU renderer -- the guest's front buffer on the window (present.h).
//
// The console's display reads the front buffer through the fetch the Swap
// builds (its swizzle in the view: (Z, Y, X, 1) for MCLA), runs every pixel's
// 8-bit value through the gamma table the title gave the device (256 entries
// per channel, 10 bits; Xenia's apply_gamma_table.xesli indexes it the same
// way) and then scales to the output. Here: the table applied to each of the
// four texels a bilinear scale reads, then mixed -- the table before the
// scaler, as on the display -- into the letterboxed viewport the renderer set.
// A 1:1 present reads exactly one texel per pixel.
//
// `gap` (push constant): an image of the frame layers (frame_layers.h) has no picture in its first
// host column and row at a render scale above 1, as the guest's full-screen draws never write them;
// the pass reads every texel at or before the gap at the gap, as the guest's resolve does for the
// front buffer (DLSS frame generation's picture without the UI, PresentPass::PrepareImage). 0 for the
// front buffer and for every image that is whole: then nothing is clamped.
//
// PRESENT_NO_RAMP (present_stretch_ps): the same bilinear stretch
// of an image the table was already applied to (FSR1's output, when its passes
// stopped short of the letterbox).
//
// PRESENT_HDR (present_hdr_ps, present_stretch_hdr_ps): the back buffer is an HDR10 swap
// chain. The picture is made exactly as above, in SDR code values, and its last step is
// hdr_output.hlsli's HdrFromSdr (or the test pattern) with the levels in the push constants.
//
// kComposeLayers (hdr_flags): the HDR frame's two layers composed in place instead of read from the
// float image HdrScene::Compose makes (hdr_scene.h; hdr_compose.hlsli): `source` is the scene, `ui`
// the UI layer, and `gap` clamps both. Used by the passes that read the layers 1:1 (this one at 1:1,
// FSR1's and the scaled present's table pass); a scaled present of four texels a pixel keeps the image.
// The HUD fade (ui_fade.h) comes in the push as `ui_alpha`, the same factor the compose pass gets, so
// a fading HUD looks the same with the compose in the present on and off.
//
// `dither_lsb` (push constant): one code of the back buffer, for the passes that write it (the
// present itself and the stretch): the picture gets output_dither.hlsli's dither in the
// back buffer's encoding, after the gamma table or the PQ encode. 0 for the passes that write an
// intermediate (FSR1's table pass and the scaled present's table pass), whose values are not
// rounded to a code, and for a draw that must not change the picture (the flicker probe); never
// on the HDR test pattern.

#include "host_pass_common.hlsli"
#include "hdr_compose.hlsli"
#include "output_dither.hlsli"
#if PRESENT_HDR
#include "hdr_output.hlsli"
#endif

struct PresentPush {
  uint source;         // front buffer view, the Swap's swizzle applied
  uint ramp;           // 256x1 R32G32B32A32_FLOAT: the table / 1023, per channel
  uint source_width;
  uint source_height;
  float origin_x;      // back buffer pixel where the image starts
  float origin_y;
  float scale_x;       // source texels per back buffer pixel
  float scale_y;
  float hdr_white;     // PRESENT_HDR only (hdr.h HdrLevels): SDR white in nits
  float hdr_peak;
  float hdr_knee;
  uint hdr_flags;
  uint gap;            // the source's first columns and rows that hold no picture: read at `gap`
  float dither_lsb;    // one code of the back buffer in its encoding (1/255, HDR10 1/1023); 0: none
  uint ui;             // kComposeLayers only: the UI layer's slot; `source` is then the scene
  float ui_alpha;      // kComposeLayers only: the HUD fade (ui_fade.h), the UI layer's share of the frame, 0..1; 1 is no fade
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<PresentPush> g_push;
#else
ConstantBuffer<PresentPush> g_push : register(b0, space4);
#endif

float3 RampAt(uint3 index) {
  return float3(g_textures[BindlessTexture2DIndex(g_push.ramp)].Load(int3(index.r, 0, 0)).r,
                g_textures[BindlessTexture2DIndex(g_push.ramp)].Load(int3(index.g, 0, 0)).g,
                g_textures[BindlessTexture2DIndex(g_push.ramp)].Load(int3(index.b, 0, 0)).b);
}

// hdr_flags bit 2 (hdr.h kHdrFlagExtendedCodes): the source is the HdrScene's float image, whose
// code values may exceed 1.
static const uint kExtendedCodes = 4u;

// hdr_flags bit 3 (hdr.h kHdrFlagInterpolatedCodes): with the extended codes, the source is the float
// scene (HDR stage 3), not 8-bit values: the table is read between its entries.
static const uint kInterpolatedCodes = 8u;

// hdr_flags bit 4 (hdr.h kHdrFlagComposeLayers): `source` is the scene (the float one or the 8-bit
// underlay) and `ui` the UI layer, both of the frame layers; each texel is their sum
// (hdr_compose.hlsli, the same as the compose pass writes) before the table, so the float image the
// compose pass makes is not needed. Goes with the extended codes. Not for PRESENT_NO_RAMP, whose
// source is an image the table was applied to.
static const uint kComposeLayers = 16u;

float3 Ramp(float3 color) {
  if ((g_push.hdr_flags & kExtendedCodes) != 0u && (g_push.hdr_flags & kInterpolatedCodes) != 0u) {
    // Linear between entry i and i + 1 (at 8-bit values this is the nearest entry's value), and
    // along the last step above the table's end (i stays 254, the fraction passes 1): continuous and
    // not clamped, so the scene's light above the game's white keeps rising. Never NaN as an index
    // (the float scene is cleaned when it is written).
    const float3 scaled = max(color, float3(0.0f, 0.0f, 0.0f)) * 255.0f;
    const uint3 index = uint3(min(floor(scaled), float3(254.0f, 254.0f, 254.0f)));
    const float3 fraction = scaled - float3(index);
    const float3 low = RampAt(index);
    const float3 high = RampAt(index + 1u);
    return low + (high - low) * fraction;
  }
  if ((g_push.hdr_flags & kExtendedCodes) != 0u) {
    // Up to 1 as below (the nearest of the 256 entries, so the 8-bit values of a frame whose UI
    // was blended in float map as the front buffer's do); above 1 the table goes on by the slope
    // of its last step, continuous and not clamped, so the excess keeps rising.
    const float3 scaled = max(color, float3(0.0f, 0.0f, 0.0f)) * 255.0f;
    float3 value = RampAt(uint3(min(scaled, float3(255.0f, 255.0f, 255.0f)) + 0.5f));
    const float3 excess = max(scaled - 255.0f, float3(0.0f, 0.0f, 0.0f));
    if (any(excess > 0.0f)) {
      value += (RampAt(uint3(255u, 255u, 255u)) - RampAt(uint3(254u, 254u, 254u))) * excess;
    }
    return value;
  }
  // The display reads the 8-bit value: UNORM conversion, D3D10+ rules.
  return RampAt(uint3(saturate(color) * 255.0f + 0.5f));
}

float3 Texel(int2 at) {
  const int2 limit = int2(g_push.source_width, g_push.source_height) - 1;
  const int2 first = int2(int(g_push.gap), int(g_push.gap));
  const int3 where = int3(clamp(at, first, limit), 0);
  float3 texel = g_textures[BindlessTexture2DIndex(g_push.source)].Load(where).rgb;
#if PRESENT_NO_RAMP
  return texel;
#else
  if ((g_push.hdr_flags & kComposeLayers) != 0u) {
    texel = ComposeLayers(texel, g_textures[BindlessTexture2DIndex(g_push.ui)].Load(where), g_push.ui_alpha);
  }
  return Ramp(texel);
#endif
}

// The pixel's colour: the picture's SDR code values, or HDR10 code values of them. `pixel`: the
// back buffer pixel counted from the picture's corner (the dither's position).
float4 Finish(float3 color, float2 p, float2 pixel) {
#if PRESENT_HDR
  HdrLevels levels;
  levels.white = g_push.hdr_white;
  levels.peak = g_push.hdr_peak;
  levels.knee = g_push.hdr_knee;
  levels.flags = g_push.hdr_flags;
  if ((levels.flags & 2u) != 0u) {
    // p is in source texels (less the half texel); the pattern covers the picture's area.
    return float4(HdrTestPattern((p + 0.5f) / float2(g_push.source_width, g_push.source_height),
                                 levels),
                  1.0f);
  }
  return float4(OutputDither(HdrFromSdr(color, levels), pixel, g_push.dither_lsb), 1.0f);
#else
  return float4(OutputDither(color, pixel, g_push.dither_lsb), 1.0f);
#endif
}

float4 main(float4 position : SV_Position) : SV_Target {
  const float2 pixel = position.xy - float2(g_push.origin_x, g_push.origin_y);
  const float2 p = pixel * float2(g_push.scale_x, g_push.scale_y) - 0.5f;
  const float2 cell = floor(p);
  const float2 f = p - cell;
  const int2 at = int2(cell);
  // At 1:1 (the image at its own size, on whole pixels) both weights are 0 and the other three
  // texels add nothing (lerp(a, b, 0) is a exactly): one texel and its three table reads instead
  // of four and twelve, the same result. Every pixel of the draw takes the same branch then.
  if (all(f == 0.0f)) {
    return Finish(Texel(at), p, pixel);
  }
  const float3 top = lerp(Texel(at), Texel(at + int2(1, 0)), f.x);
  const float3 bottom = lerp(Texel(at + int2(0, 1)), Texel(at + int2(1, 1)), f.x);
  return Finish(lerp(top, bottom, f.y), p, pixel);
}
