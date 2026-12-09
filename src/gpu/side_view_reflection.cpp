// MCLA GPU renderer -- the road reflection side view: its identities, its setting and its samples.
// See side_views.h.
//
// The game draws the road reflection into a small side view:
// reflection view draws the LOD city again with the MAIN camera and the geometry mirrored about a
// plane by the vertex shader (gReflectionParams.z), 53 to 277 draws a frame, every frame, into
//   colour k_2_10_10_10_FLOAT (7e3) at EDRAM tile 128, pitch 320, 2 samples, and
//   depth kD24FS8 at tile 0, pitch 320, 2 samples,
// both bound through a surface declared 256x256; it is resolved into a 256x256 k_16_16_16_16_EXPAND
// texture of one level. Every reflective city material reads that one texture with its screen UV (plus
// a ripple): wet roads, windows and water, so one image serves all of them. It stretches 256x256 over
// the whole screen, which is why it is soft.
//
// The class: both identities, at 512 or 768 texels per side at 720p, scaling with the output up
// to 1536 texels. The enhanced targets use one
// host sample whenever the scale is above the guest's (the resolve averages the samples of a colour
// source; at 2x or more a pixel is a quarter of the guest's, one sample there is denser than the guest's
// two at 1x). At 1x it keeps the guest's 2: `game` is the game's own picture.
//

#include <cstdint>
#include <string>

#include "settings/larecomp_settings.h"
#include <rex/xenos/format.h>

#include "edram.h"
#include "live_text.h"
#include "side_views.h"


namespace mcla::gpu {

namespace {

namespace xe = rex::xenos;

constexpr uint16_t kPitch = 320;
constexpr uint8_t kSamples = 2;
constexpr uint16_t kColorBase = 128;
constexpr uint16_t kDepthBase = 0;
constexpr uint32_t kDeclared = 256;  // the surface's declared width and height

bool Matches(const EdramKey& key, uint32_t size_bits) {
  if (key.pitch != kPitch || key.samples != kSamples || key.reserved != 0) {
    return false;
  }
  // The declared size, where it is known: any other size at these keys is not this view.
  if (size_bits != 0 && !side_views::DeclaredSize(size_bits, kDeclared, kDeclared)) {
    return false;
  }
  if (key.depth) {
    return key.base_tiles == kDepthBase &&
           key.format == uint8_t(xe::DepthRenderTargetFormat::kD24FS8);
  }
  return key.base_tiles == kColorBase &&
         key.format == uint8_t(xe::ColorRenderTargetFormat::k_2_10_10_10_FLOAT);
}

std::string Setting() {
  static LiveText text("mcla_gpu_reflection_resolution");  // the render thread does not read the cvar's string (live_text.h)
  return text.Get();
}

// A step of the grid of twentieths, from 0.05 up (a test: 1.5x is 30).
Scale TestScale() {
  const double value = larecomp::settings::mcla_gpu_reflection_scale.Get();
  if (!(value >= 0.05)) {
    return Scale::None();
  }
  return Scale{uint32_t(value * double(Scale::kDenominator) + 0.5)};
}

uint32_t HostSamples(Scale scale, uint32_t guest_samples) {
  // At the guest's size the game's own samples; above it one (see the top).
  return scale.unit() || scale < Scale{} ? guest_samples : 1u;
}

}  // namespace

const SideViewRule kReflectionRule = {
    .view = SideView::kReflection,
    .name = "road reflection",
    .matches = Matches,
    .setting = Setting,
    // `auto` is game on Low, high on Mid and High (gpu_class.h).
    .effect = gpu_class::Effect::kReflectionResolution,
    .test_scale = TestScale,
    .host_samples = HostSamples,
    .scale_for_output = RoadReflectionScale,
};

}  // namespace mcla::gpu
