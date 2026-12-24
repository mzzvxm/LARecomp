#pragma once
// ===========================================================================
// LARecomp shader pack builder -- variant "headlight": the lit shaders add the headlights of the cars as spot lights
// ===========================================================================
// In the original game, car headlights do not light the city. The affected city shaders (the
// 120 pixel shaders named ...PSMultiLight, ...PSMultiLightEnv, ...PSMultiLightInterior and the debug ones, in the RPF: every city material, the props
// and the traffic cars' body, xAmbientVehicle) add up their light as `lights + gLightAmbient`, and then multiply the sum by what the surface is
// (or add it to the car's colour): the grid's four lamps per pixel, the three dynamic slots, then the ambient. This variant adds one more term to that
// sum, the sum of up to four spot lights the host hands over for the frame (src/gpu/headlight_rig.h: the player's car, the nearest opponents and
// traffic cars): the light is on a car's headlights, lights what is in the cone, in front of the car, and is not any of the game's lights.
//
// What the edit changes, in every shader that has the shapes it knows:
//   1. `float4 hlLight = HeadlightLight(<the pixel's world position>);` at the start of main (after the registers are declared). The world position is the
//      interpolant the shader's own light grid lookup is made with: the grid is indexed by `LightSortScaleBias.xy * (world x, world z) + .zw`, and the
//      line that does it (`rD.zw = rS.xz * LightSortScaleBias.xy + LightSortScaleBias.zw;`) names the register; a register that nothing writes before is an
//      interpolant (`float4 rS = iTexCoordK;`), and one that is made by copies (`rD.y = max(rS.x, rS.x);`, the road's and the sidewalk's) leads to the
//      interpolant by the copies. The pixel's height is the interpolant's remaining component.
//   2. `+ hlLight.<swizzle>` appended to the statement(s) that add the ambient colour (`rD.xyz = rS.xyz + gLightAmbient.xyz;`, with the swizzle of the
//      ambient and of the sum permuted as the translator does, or `ps = gLightAmbient.x + rS.w;` one channel at a time): a term of the sum, so the shader
//      multiplies it by its albedo (or adds it to the car's colour) as it does for every lamp. A channel of the term follows its swizzle: the sum's lanes
//      are in the order the ambient's swizzle says.
//   3. The helper block before main: HeadlightLight() and its shadow hook HeadlightShadow(), and the constants' declarations (a 1072 byte block after the
//      608 byte SharedConstants: src/gpu/headlight_rig.h HeadlightConstants, c38 to c79 of the block; the SPIR-V side reads them from the shared
//      constants' address).
//
// The helper (HeadlightLight): the pixel's normal is the geometric one from the derivatives of its world position, turned to face the camera (the
// camera's position is in the block); a box test against the box all the lights reach (the host's early-out, so that a pixel outside every cone pays for
// the derivatives, the normal and 3 compares); then, per light (at most four): the distance and the reach window, the cone (a smooth step between the
// outer and the inner cosine), the inverse square fall-off 1 / (1 + (d/D)^2), a wrapped surface term (saturate(w + (1 - w) N.L): a road seen at a grazing
// angle keeps a share), a low beam's cut-off (nothing a little above the lamp), and a fade near the lamp. The numbers are
// src/gpu/headlight_rig_rules.h's (LampScale is the CPU twin; the variant's test checks that the `kHl...` constants here are those).
// The shadow hook: a light with a valid local shadow view (src/gpu/local_shadow_types.h) multiplies its term by the share of a small box of the atlas that is lit: the 4 x 4
// texels around the point are read by FOUR GATHERS (every texel, so no thin shadow falls between taps), each compared with the game's `>=` against the receiver's depth at that
// texel on the RECEIVER'S OWN PLANE (the surface's slope from its normal and the view's matrix, so a road at a grazing angle needs no bias margin), and counted by the part of it
// the kernel covers; the kernel's half width is 0.5 texel at a contact and up to 1.5 far from the blocker (the lamp's disc through the average blocker: contact hardening), and
// the shadow fades out over the last 5 percent of the view's tile (src/gpu/light_shadow_filter.h is the CPU twin and says why; the views are in the block; the views of a light
// are in g_HlShadowOf and g_HlShadowOfB; no atlas bound: lit). It was a box of 3 x 3 texels with a four tap shortcut, and before it four point compares (a staircase of texels on
// every edge). A LIGHT IS A CAR'S (one term for the pair of headlamps) AND HAS UP TO TWO VIEWS, one from each lamp: its share is the mean of the views'
// it has (version 4: a pole that both lamps light casts two shadows, and a car's shadow has the half-lit band of one lamp); no lookup is made for a term that is zero already.
//
// What the transform leaves out (it says `skip`, with the reason, and the renderer draws the game's own shader for it): a shader that reads no light grid
// (the pedestrians, the road studs, the foliage's trunks and impostors, the glass ...), one whose world position is not an interpolant or a copy of one,
// and one whose ambient is not added in a statement of the shapes above (the interior shaders pick it with a flag: `select(flag, constant, gLightAmbient)`).
// On the retail game the census is in headlight_test.cpp.
//
// Alpha test twin: the variant has one (its row in the chain's table, spec_twin): a draw with the alpha test or alpha to coverage takes the same text
// compiled with the shader's own spec mask (the word's bit 0).
//
// The chain (shaderpack/variant_chain.h): the variant is feature kFeatureHeadlight (9). Its block of constants is declared at the offset the chain gives it
// (StageContext::constants_offset: byte 608 alone, which is the text of version 2 of the pack), so it composes with the G-buffer's stage (feature 10) on the
// PSMultiLight shaders both edit: the headlight's edits come first and the G-buffer's go on the text they leave. This stage's anchors (the cube map's line, the
// ambient sum's statements, `void main(`) are lines the G-buffer's stage (shaderpack/variants/gbuffer.cpp: the output list, the write after
// `oC0 = applyBlendPremult(oC0);`, the helper before main) does not rewrite.
//
// Runtime: src/gpu/pipelines.cpp WantedFeatures asks for the feature while the rig has a light (headlight_rig.h VariantSelected) and the shader store takes the
// word of the pack that has the most of the wanted features (the twin for a draw whose key is spec variant 1); src/gpu/scene.cpp Scene::FillVariantBlock fills the
// block (the frame's lights).
// ===========================================================================

#include <string_view>

#include "shaderpack/variant_pack.h"

namespace larecomp::shaderpack {

// Hand bumped: the edits, the helper or the checks of this variant (its stamp line variants_headlight_version).
// 2: the beam's calibration (peak 2.0, half distance 26 m: the road is lit out to 40 m), a new helper text: the packs are built again.
// 3: the shadow lookup is a soft box of 3 x 3 texels instead of four point compares: a new helper text.
// 4: a light has up to two shadow views, one for each headlamp of its car, and its share is their mean; eight views and a second view table in the block, 1072 bytes
// instead of 672: a new helper text and a new block, and the G-buffer's block after it (the composed shaders) moves from byte 1280 to 1680.
// 5: the shadow lookup is four Gathers of the 4 x 4 footprint compared at the receiver's plane, a contact hardening box and a fade at the view's border, instead of the 3 x 3 box
// with its four-tap shortcut that lost every shadow thinner than a box: a new helper text (HeadlightShadow takes the surface's normal); the
// block of constants is the same 1072 bytes.
// 9: a lamp behind the plane of a downward surface adds nothing to it (it lit the underside of a road deck from the road above): a new helper text.
// 10: the share of a view's shadow still missing (the view's last word) is added while the views pass to another car: a new helper text.
inline constexpr uint32_t kHeadlightVariantVersion = 10;

// The pixel shaders, found by name: every one of the lit family.
inline constexpr std::string_view kHeadlightSuffixes[] = {"__PSMultiLight", "__PSMultiLightEnv", "__PSMultiLightInterior", "__PSMultiLightDebug",
                                                          "__PSMultiLightNFLDebug"};

VariantDef MakeHeadlightVariant();

// The text transform alone (pure; public for tests). Returns `skip` for a shader whose shapes the edits do not know (with the reasons below), an
// error only for a text that came out wrong after the edits.
VariantTransformResult TransformHeadlightHlsl(const VariantShader& shader, std::string_view hlsl, const StageContext& ctx = SoloContext(kFeatureHeadlight));

// The reasons a shader is left out (also what the tests look for).
inline constexpr std::string_view kHeadlightSkipNoGrid = "it reads no light grid";
inline constexpr std::string_view kHeadlightSkipPosition = "its world position is not an interpolant or a copy of one";
inline constexpr std::string_view kHeadlightSkipAmbient = "its ambient light is not added in a statement of a shape these edits know";

// The HLSL of the helper block (the constants' declarations are separate), for tests: the text of every `static const float kHl...` line is in it.
std::string_view HeadlightHelperText();

}  // namespace larecomp::shaderpack
