// LARecomp shader pack builder -- variant "glow_soft": the glow sprites' visibility as a share of depth taps
// (see glow_soft.h).

#include "shaderpack/variants/glow_soft.h"

#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include "shaderpack/pack_format.h"
#include "shaderpack/variants/bindless_slots.h"
#include "shaderpack/variants/text_edit.h"

namespace larecomp::shaderpack {

using namespace textedit;

namespace {

// Interpolate comparison results at the tap's position. Interpolating the depths would put a
// fictitious surface between the foreground and background at an occluding edge.
constexpr std::string_view kDepthCoverage = R"HLSL(
float GlowDepthCoverage(Texture2D<float4> depthMap, SamplerState depthSampler, float2 size,
                        float2 uv, float limit, bool strictCompare, bool decodeDepth)
{
    float2 texel = uv * size - 0.5;
    float2 weight = frac(texel);
    float4 depth = depthMap.GatherRed(depthSampler, (floor(texel) + 1.0) / size);
    if (decodeDepth)
    {
        depth = float4(pwlGammaToLinearScalar(depth.x), pwlGammaToLinearScalar(depth.y),
                       pwlGammaToLinearScalar(depth.z), pwlGammaToLinearScalar(depth.w));
    }
    float4 pass = strictCompare ? float4(limit > depth) : float4(!(depth > limit));
    return lerp(lerp(pass.w, pass.z, weight.x), lerp(pass.x, pass.y, weight.x), weight.y);
}
)HLSL";

// The trail and star use a disc of 24 taps. Test the outside eight first for fully clear and
// fully hidden glows. The trail bypasses the test when the guest's depth guard is false.
//
// THE SCREEN'S EDGE (version 2). The depth copy's sampler clamps, so a tap outside the screen reads the EDGE pixel
// of the copy, which is not what covers a lamp that is off the screen (a lamp 40 pixels beyond the edge is tested against the pixel at
// the edge in its row: a pole, a wall or the car's own side there hides the whole glow, and a traffic car's headlight halo goes out
// as the car reaches the edge of the frame). A tap that is outside the screen now counts the less the farther outside it is: its answer
// is blended to "visible" over 16 pixels (kGlowSoftEdgeFade), so a tap a few pixels outside still reads the edge pixel beside the
// lamp, and a glow whose centre is 16 pixels or more outside is shown in full (what of its halo is on the screen is not tested: nothing
// on the screen can say what hides a lamp that is not on it). A tap on the screen is the game's compare, as before.
constexpr std::string_view kHelper = R"HLSL(// LARecomp variant glow_soft (src/shaderpack/variants/glow_soft.cpp): the visibility of a glow sprite as the
// share of 24 depth taps on a disc of radius 2.5 pixels of the game's 1280x720 screen round its projected centre
// that pass the game's compare, in place of the one tap at the centre. The disc is in guest pixels, so it is the
// same part of the picture at every render scale. The sprite shows in full while half of the taps or more pass
// and fades below that, along a smoothstep (a plateau where a lamp mostly sits, the fade in the middle). The outer 8 taps (16..23) are taken first and settle every glow that is not at an edge.
static const float2 kGlowDisc[24] = {
    float2( 0.144338,  0.000000), float2(-0.184342,  0.168873), float2( 0.028217, -0.321513),
    float2( 0.232351,  0.303061), float2(-0.426393, -0.075423), float2( 0.403917, -0.256939),
    float2(-0.135102,  0.502574), float2(-0.257655, -0.496099), float2( 0.559008,  0.204149),
    float2(-0.581555,  0.240057), float2( 0.280348, -0.599087), float2( 0.207170,  0.660490),
    float2(-0.624412, -0.361860), float2( 0.732507, -0.161040), float2(-0.447038,  0.635865),
    float2(-0.103276, -0.796974), float2( 0.634013,  0.534347), float2(-0.853183,  0.035282),
    float2( 0.622332, -0.619303), float2(-0.041636,  0.900426), float2(-0.592151, -0.709594),
    float2( 0.938032,  0.126211), float2(-0.794793,  0.552996), float2( 0.217183, -0.965401)
};

float GlowTapPasses(Texture2D<float4> depthMap, SamplerState depthSampler, float2 size,
                    float2 guestPixel, float limit, bool strictCompare, bool decodeDepth)
{
    float passes = GlowDepthCoverage(depthMap, depthSampler, size,
        guestPixel * float2(1.0 / 1280.0, 1.0 / 720.0), limit, strictCompare, decodeDepth);
    float2 outside = max(max(-guestPixel, guestPixel - float2(1280.0, 720.0)), 0.0);
    return lerp(passes, 1.0, saturate(max(outside.x, outside.y) * (1.0 / 16.0)));
}

float GlowVisibleShare(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 uv, float limit, bool testOn, bool strictCompare)
{
    [branch]
    if (!testOn)
    {
        return 1.0;
    }
    Texture2D<float4> depthMap = g_Texture2DDescriptorHeap[BindlessTexture2DIndex(TFETCH_INDEX(resourceDescriptorIndex))];
    SamplerState depthSampler = g_SamplerDescriptorHeap[BindlessSamplerIndex(samplerDescriptorIndex)];
    float2 size = float2(getTexture2DDimensions(depthMap));
    bool decodeDepth = (resourceDescriptorIndex & TFETCH_GAMMA_BIT) != 0;
    float2 guestPixel = uv * float2(1280.0, 720.0);
    float passed = 0.0;
    [unroll]
    for (int i = 16; i < 24; ++i)
    {
        passed += GlowTapPasses(depthMap, depthSampler, size, guestPixel + kGlowDisc[i] * 2.5,
                               limit, strictCompare, decodeDepth);
    }
    [branch]
    if (passed == 0.0 || passed == 8.0)
    {
        return passed * (1.0 / 8.0);
    }
    [unroll]
    for (int j = 0; j < 16; ++j)
    {
        passed += GlowTapPasses(depthMap, depthSampler, size, guestPixel + kGlowDisc[j] * 2.5,
                               limit, strictCompare, decodeDepth);
    }
    float visible = saturate(passed * (2.0 / 24.0));
    return visible * visible * (3.0 - 2.0 * visible);
}
)HLSL";

// What one of the two shaders is edited at: the tap and what the game compares it with (anchors that must
// each be found once, in this order, so the compare is the one the helper stands for), and the colour write.
struct Shape {
  std::string_view tap;       // the game's one tap, replaced
  std::string_view tap_call;  // its replacement: the helper's call and the "depth" that carries its answer
  std::string_view colour;    // the colour write, multiplied by the share
};

// PSTrailSeedRT: r3.xy = (r1.yx / r1.w), the tap at r3.yx; the compare r3.x > 1 - r0.z is only made when
// r0.z > 0 (r1.y); p0 = no compare passed.
constexpr Shape kTrailShape = {
    "r3.x = tfetch2D(DepthMapSampler_Texture2DDescriptorIndex, DepthMapSampler_SamplerDescriptorIndex, r3.yx, "
    "float2(0, 0)).x;",
    "float glowShare = GlowVisibleShare(DepthMapSampler_Texture2DDescriptorIndex, "
    "DepthMapSampler_SamplerDescriptorIndex, r3.yx, c255.w - r0.z, r0.z > 0.0, false);\n"
    "\tr3.x = glowShare > 0.0 ? -1.0e20 : 1.0e20;",
    "oC0.xyz = saturate(r2.wwww * r2.xyzz + c254.yyyy);",
};

// PSSeedRT1: the tap at r1.xy; the star draws when c255.x - r0.z is greater than the depth (no guard).
constexpr Shape kStarShape = {
    "r0.w = tfetch2D(DepthMapSampler_Texture2DDescriptorIndex, DepthMapSampler_SamplerDescriptorIndex, r1.xy, "
    "float2(0, 0)).x;",
    "float glowShare = GlowVisibleShare(DepthMapSampler_Texture2DDescriptorIndex, "
    "DepthMapSampler_SamplerDescriptorIndex, r1.xy, c255.x - r0.z, true, true);\n"
    "\tr0.w = glowShare > 0.0 ? -1.0e20 : 1.0e20;",
    "oC0.xyz = saturate(r1.zyx * r2.xyz);",
};

// PSGlowSeedRT weighs its five depth votes before computing the sprite's radial profile. Replace
// each vote at its existing position, keeping the centre and rim weights and the colour math.
constexpr std::string_view kRoundTaps =
    "r1.x = tfetch2D(DepthMapSampler_Texture2DDescriptorIndex, DepthMapSampler_SamplerDescriptorIndex, r1.xw, float2(0, 0)).x;\n\t"
    "r1.y = tfetch2D(DepthMapSampler_Texture2DDescriptorIndex, DepthMapSampler_SamplerDescriptorIndex, r1.zy, float2(0, 0)).x;\n\t"
    "r1.z = tfetch2D(DepthMapSampler_Texture2DDescriptorIndex, DepthMapSampler_SamplerDescriptorIndex, r4.yx, float2(0, 0)).x;\n\t"
    "r1.w = tfetch2D(DepthMapSampler_Texture2DDescriptorIndex, DepthMapSampler_SamplerDescriptorIndex, r4.wz, float2(0, 0)).x;\n\t"
    "r0.w = tfetch2D(DepthMapSampler_Texture2DDescriptorIndex, DepthMapSampler_SamplerDescriptorIndex, r3.zw, float2(0, 0)).x;";

constexpr std::string_view kRoundCoverage = R"HLSL(Texture2D<float4> glowDepth = g_Texture2DDescriptorHeap[BindlessTexture2DIndex(TFETCH_INDEX(DepthMapSampler_Texture2DDescriptorIndex))];
    SamplerState glowSampler = g_SamplerDescriptorHeap[BindlessSamplerIndex(DepthMapSampler_SamplerDescriptorIndex)];
    float2 glowDepthSize = float2(getTexture2DDimensions(glowDepth));
    bool glowDecodeDepth = (DepthMapSampler_Texture2DDescriptorIndex & TFETCH_GAMMA_BIT) != 0;
    r1.x = GlowDepthCoverage(glowDepth, glowSampler, glowDepthSize, r1.xw, r0.z, true, glowDecodeDepth);
    r1.y = GlowDepthCoverage(glowDepth, glowSampler, glowDepthSize, r1.zy, r0.z, true, glowDecodeDepth);
    r1.z = GlowDepthCoverage(glowDepth, glowSampler, glowDepthSize, r4.yx, r0.z, true, glowDecodeDepth);
    r1.w = GlowDepthCoverage(glowDepth, glowSampler, glowDepthSize, r4.wz, r0.z, true, glowDecodeDepth);
    r0.w = GlowDepthCoverage(glowDepth, glowSampler, glowDepthSize, r3.zw, r0.z, true, glowDecodeDepth);)HLSL";

// The identity edit that says the context is there exactly once; it changes nothing.
bool FindOnce(std::string& text, std::span<const Piece> pieces, std::string_view what, std::string* error) {
  return ReplaceOnce(text, pieces, 0, pieces.size() - 1, what,
                     [](std::string_view group) { return std::string(group); }, error);
}

// The game's compare of the round glow, from the tap on: the limit 1 - r0.z, the compare, the guard
// r0.z > 0 and p0 = no compare passed.
bool CheckTrailCompare(std::string& text, std::string* error) {
  static constexpr Piece kLimit[] = {
      Lit(kTrailShape.tap),
      Ws(1),
      Lit("r0.w = saturate(-r1.z * c255.y + c255.w);"),
      Ws(1),
      Lit("ps = c255.w - r0.z;"),
      Ws(1),
      Lit("r1.x = ps;"),
      Ws(1),
      Lit("r1.x = r3.x > r1.x;"),
  };
  static constexpr Piece kGuard[] = {
      Lit("ps = r0.z > 0.0;"),
      Ws(1),
      Lit("r1.y = ps;"),
      Ws(1),
      Lit("r1.x = r1.y * r1.x;"),
      Ws(1),
      Lit("p0 = r1.x == 0.0;"),
  };
  return FindOnce(text, kLimit, "the round glow's depth tap and the compare with 1 - TexCoord0.z", error) &&
         FindOnce(text, kGuard, "the round glow's TexCoord0.z > 0 guard and p0", error);
}

// The star's compare, from the tap on: the limit c255.x - r0.z greater than the depth, p0 = it passed.
bool CheckStarCompare(std::string& text, std::string* error) {
  static constexpr Piece kCompare[] = {
      Lit(kStarShape.tap),
      Ws(1),
      Lit("ps = c255.x - r0.z;"),
      Ws(1),
      Lit("r1.x = ps;"),
      Ws(1),
      Lit("r0.w = r1.x > r0.w;"),
      Ws(1),
      Lit("p0 = r0.w != 0.0;"),
  };
  return FindOnce(text, kCompare, "the star's depth tap and the compare with 1 - c255.x", error);
}

bool EditRoundCompare(std::string& text, std::string* error) {
  static constexpr Piece kLimit[] = {Lit("ps = c255.w - r0.z;"), Ws(1), Lit("r0.z = ps;"), Ws(1),
                                     Lit("r4.xyzw = r1.zzzz * c255.yzzx + r3.wzwz;"), Ws(1),
                                     Lit("r1.xyzw = r1.zzzz * c255.wwyx + r3.zwzw;"), Ws(1), Lit(kRoundTaps)};
  constexpr std::string_view kCentreCompare = "r0.y = r0.z > r0.w;";
  constexpr std::string_view kRimCompare = "r1.xyzw = r0.zzzz > r1.xyzw;";
  return FindOnce(text, kLimit, "the round seed's depth limit and five taps", error) &&
         ReplaceAllExactly(text, kRoundTaps, kRoundCoverage, 1, "the round seed's five taps", error) &&
         ReplaceAllExactly(text, kCentreCompare, "r0.y = r0.w;", 1, "the round seed's centre compare", error) &&
         ReplaceAllExactly(text, kRimCompare, "", 1, "the round seed's rim compare", error);
}

}  // namespace

VariantTransformResult TransformGlowSoftHlsl(const VariantShader& shader, std::string_view hlsl) {
  VariantTransformResult result;
  const bool trail = shader.name == kGlowSoftTrail.name;
  const bool round = shader.name == kGlowSoftRound.name;
  if (!trail && !round && shader.name != kGlowSoftStar.name) {
    result.error = std::format("{} is not one of the glow sprites' shaders", shader.name);
    return result;
  }
  const Shape& shape = trail ? kTrailShape : kStarShape;
  std::string text = NormalizeNewlines(hlsl);
  std::string error;
  const auto fail = [&](std::string why) {
    result.ok = false;
    result.hlsl.clear();
    result.error = std::string(shader.name) + ": " + std::move(why);
    return result;
  };

  if (round) {
    if (!EditRoundCompare(text, &error)) return fail(std::move(error));
  } else {
    if (!(trail ? CheckTrailCompare(text, &error) : CheckStarCompare(text, &error)) ||
        !ReplaceAllExactly(text, shape.tap, shape.tap_call, 1, "the glow's one depth tap", &error)) {
      return fail(std::move(error));
    }
    const std::string colour(shape.colour);
    const std::string colour_scaled = colour.substr(0, colour.size() - 1) + " * glowShare;";
    if (!ReplaceAllExactly(text, colour, colour_scaled, 1, "the glow's colour write", &error)) {
      return fail(std::move(error));
    }
  }

  static constexpr Piece kMain[] = {Lit("#ifndef __spirv__"), Ws(0), Lit("[shader(\"pixel\")]"), Ws(0),
                                    Lit("#endif"),            Ws(0), Lit("void main(")};
  if (!ReplaceOnce(text, kMain, 0, 6, "pixel shader main",
                   [round](std::string_view group) {
                     std::string helper = std::string(kBindlessIndexHlsl) + std::string(kDepthCoverage);
                     if (!round) helper += kHelper;
                     return helper + "\n" + std::string(group);
                   }, &error)) {
    return fail(std::move(error));
  }

  // What the text must hold now: the helper's definition and the shader's one call, three uses of the share,
  // and no depth tap of the game's left.
  const size_t calls = CountOccurrences(text, "GlowVisibleShare(");
  const size_t shares = CountOccurrences(text, "glowShare");
  const size_t old_taps = CountOccurrences(text, "tfetch2D(DepthMapSampler_Texture2DDescriptorIndex");
  const size_t depth_coverage = CountOccurrences(text, "GlowDepthCoverage(");
  if (calls != (round ? 0u : 2u) || shares != (round ? 0u : 3u) || old_taps ||
      depth_coverage != (round ? 6u : 2u)) {
    return fail(std::format("the transformed HLSL has {} visibility calls, {} share uses, {} stock depth taps "
                            "and {} coverage calls", calls, shares, old_taps, depth_coverage));
  }
  result.ok = true;
  result.hlsl = std::move(text);
  return result;
}

VariantDef MakeGlowSoftVariant() {
  VariantDef def;
  def.feature = kFeatureGlowSoft;
  def.name = "glow_soft";
  def.version = kGlowSoftVariantVersion;
  def.pixel_shaders = {kGlowSoftTrail, kGlowSoftStar, kGlowSoftRound};
  def.needs_rpf = true;  // xstar_glow lives in the RPF (effects, fxl_final/0xA5EA667B), not in the executable
  def.transform = [](const VariantShader& shader, std::string_view hlsl, const StageContext&) {
    return TransformGlowSoftHlsl(shader, hlsl);
  };
  return def;
}

}  // namespace larecomp::shaderpack
