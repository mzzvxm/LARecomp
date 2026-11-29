// MCLA GPU renderer -- the HUD's and the menus' render-to-texture views (the minimap, the quick map, the phone's screen, and the page of the pause menu,
// the garage and the GPS map) as a side view class that follows the render scale: its identities and its setting. See side_views.h.
//
// The map overlay has a fixed guest-sized target.
// The HUD and the 3D UI read these off-screen views as bitmaps.
// The pitch-160 foliage bakes have their own class (side_view_foliage_impostor.cpp).
//   colour k_8_8_8_8 at tile 224, pitch 280, 4 samples + depth kD24FS8 at tile 0, pitch 280, 4 samples, declared 256x256   (about 37 draws a frame)
//   colour k_8_8_8_8 at tile 168, pitch 240, 4 samples, no depth,                                       declared 220x220   (43 to 84 draws a frame)
// The D-pad up quick map replaces the 220x220 minimap with a larger overlay:
//   colour k_8_8_8_8 at tile   0, pitch 760, 4 samples, no depth,                                       declared 749x430   (216 draws a frame)
// The matching map targets share this
// colour format, sample count and declared size. Other passes use tile 0 for depth at other pitches (e.g. 1280 for the scene, 520 for environment maps).
// Menus that draw over the world (pause, garage, showroom and GPS map) use another target:
//
//   colour k_8_8_8_8 at tile 960, pitch 960, 2 samples + depth kD24FS8 at tile 0, pitch 960, 2 samples, declared 960x640   (57 to 103 draws a frame)
// The 220x220 one is read by xrage_im PS_Textured after the composite marker as an unnamed 220x220 k_8_8_8_8 texture: the HUD's minimap (the radar disc the
// player sees at the corner of the screen: roads, blips, the player's arrow). One 256x256 product is read by xUnlitCustomDepth and xGloss shaders as an unnamed
// 256x256 k_8_8_8_8 texture: a Flash movie drawn into a texture for the 3D UI (the Sidekick phone's screen: the contact's photo, the message text).
// The pitch-280 surface also writes other products.
// The 960x640 texture is sampled by xGloss PS_TexturedGloss, xUnlitRuntimeAlpha PS_Textured and xUnlitRuntimeColor PS_Textured after the composite marker, as an
// unnamed k_8_8_8_8 texture used in pause, garage and map views.
// It carries a movie drawn on a 3D panel, like the phone screen. The 960x640 target is used by the pause and GPS map panels.
// The target uses the guest extent. Its draws occur before the composite marker.
//
//
// None of them is "an image of the screen" (their sizes are not the screen's halvings), so at every render scale they were made at the guest's size: a 220x220
// disc stretched over about 230 pixels at 720p and three times that at 4K, a phone screen of 256x256 texels over a quarter of the 4K picture, a 960x640 page over
// the card's 1000 or more pixels at 1080p and three times that at 4K. The soft details come from the source texels.
// Improving source detail requires drawing these target views at a higher resolution.
// Scene::UiSharpContext also applies UI sharpening to Flash draws inside the scaled targets
// (ui_sharp.h Context::kMovie).
//
// The class: the identities in side_view_ui_map.h, at the SCREEN's scale (the render scale the images of the screen are made at) when that is at least ui_sharp's kMinMagnification
// (1.25x of the console's picture: below it the class is at the guest's size, so 720p at a render scale of 1 is the game's own, target for target; side_views.h
// OutputScale), with the guest's samples (4 or 2: the same pipelines as at 1x, no new sample count to build), moved live by mcla_ui_minimap_scale. Off the class is at 1x
// and changes nothing: the game's own targets, shader for shader. Everything else is the reflection class's machinery (side_views.h): the viewport, scissor, clears and
// the resolves' rectangles follow the target's scale, the products are read at their own scale (Product::own_scale), a class member that cannot be made for want of video
// memory steps down.
//
// WHAT READS THEM, AND WHAT COULD BREAK (read in the code, not run):
//  - The HUD's draw of the 220x220 product: PS_Textured with UV from the vertices (normalised): the finer product is read as it is, at any scale. The 256x256
//    product by the 3D UI shaders: UV too. No shader of the census reads these textures with a texel size constant (xrage_im PS_Textured, xGloss and xUnlit shaders:
//    one fetch each, the offset is float2(0, 0)). The 960x640 product is read by the same three shaders (xGloss, xUnlitRuntimeAlpha, xUnlitRuntimeColor: one bitmap fetch each).
//  - The quick map is read after the marker by the same xrage_im PS_Textured (5CA2EECD341441FF):
//    one normalized UV fetch, so it can use the product at its own scale. The logs show no lock write-back for the 749x430 texture at 06acd000.
//
//  - The views' own draws (the roads, the blips, the clipping quads, the page's text and panels) use the guest's viewport and scissor in guest pixels, which every target
//    scale scales (ComputeViewport(state, depth, scale), Scale::Edge); lines and points whose width is set in guest pixels (RB/PA registers) would come out thinner against the
//    map at a larger scale.
//  - The resolves make each product at its source scale. The guest CPU readback still uses guest texels.
//  - The identities share EDRAM tiles with other passes (tile 224 is also the 8x8 target at pitch 80; tile 0 is the depth of several): the declared size tells the
//    uses apart (Matches checks the declared size when known), and another pass's use of the depth identity is a foreign use with a target of its own.
//  - Cost: 2.25x makes 576x576 and 495x495 targets at 4 samples (a few MiB each) and a 2160x1440 page at 2 samples with its depth (about 50 MiB; 88 MiB at 3x),
//    made when a menu first uses it; the draws a frame are the game's. A target that cannot be made steps the class down (ONE STEP FOR ALL).
//
//
//
//
//
//
//
//
//
//
//

#include <cstdint>
#include <string>

#include "settings/larecomp_settings.h"
#include <rex/xenos/format.h>

#include "edram.h"
#include "side_view_ui_map.h"
#include "side_views.h"
#include "ui_sharp.h"

namespace mcla::gpu {

namespace {

namespace xe = rex::xenos;

// The class and the UI sharpening move at the same render scale (side_views.h kFollowMinScale).
static_assert(side_views::kFollowMinScale == uint32_t(ui_sharp::kMinMagnification * float(Scale::kDenominator) + 0.5f),
              "the UI map views follow the render scale from the scale at which the UI sharpening starts");

static_assert(ui_map_views::kColorFormat == uint8_t(xe::ColorRenderTargetFormat::k_8_8_8_8));
static_assert(ui_map_views::kDepthFormat == uint8_t(xe::DepthRenderTargetFormat::kD24FS8));

std::string Setting() {
  return larecomp::settings::mcla_ui_minimap_scale.Get() ? "on" : "off";
}

bool Enabled() {
  return larecomp::settings::mcla_ui_minimap_scale.Get();
}

uint32_t HostSamples(Scale, uint32_t guest_samples) {
  // The guest's own samples at any scale: the pipelines of these draws exist at that count, and the resolve reads every one of them.
  return guest_samples;
}

}  // namespace

const SideViewRule kUiMapRule = {
    .view = SideView::kUiMap,
    .name = "UI map views",
    .matches = ui_map_views::Matches<EdramKey>,
    .setting = Setting,
    .effect = gpu_class::Effect::kReflectionResolution,  // unused: the class has no `auto` row (follows_output)
    .test_scale = nullptr,
    .host_samples = HostSamples,
    .follows_output = true,
    .enabled = Enabled,
};

}  // namespace mcla::gpu
