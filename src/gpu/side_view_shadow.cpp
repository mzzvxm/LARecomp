// MCLA GPU renderer -- the sun's shadow cascades as a side view class: its identity, its setting and its
// samples. See side_views.h.
//
// While the sun casts shadows, the game records four cascades.
// In clear weather from 8 to 17 hours, that is about 1,300 draws per frame
// (89% depth only), each into
//   depth kD24S8 at EDRAM tile 0, pitch 640, 4 samples, no colour target, declared 640x640,
// and resolves them with ONE sample each (sample bits 1, host sample 0 of 4) into the quadrants of a
// 1280x1280 k_24_8 texture, the atlas (base 06E65000; the rect (0,0)-(640,640) to the points (0,0), (0,640),
// (640,0), (640,640): cascades 1 to 4). The shadow collector (phase 0x1000: the PS_ShadowBlend and
// PS_ShadowBlendAlpha of every material) looks the atlas up with UV from the light matrices c64-c79 and
// writes a screen sized mask; the lit shaders read only that mask.
//
// The class: the one depth identity above, at a scale of its own (the setting: 2x = four cascades of
// 1280x1280 in an atlas of 2560x2560, 26 MB; 3x = 1920x1920 and 3840x3840, 59 MB; R32F) with ONE host sample
// whenever the scale is above the guest's: the resolve reads one sample, so three quarters of the game's
// 4x multisampled raster and bandwidth are spent for nothing, and at 2x one sample of a texel a quarter of
// the size is as dense as the guest's four (the draw count does not change with the size: the cascade pass
// costs about what the game's does). At 1x it keeps the guest's 4 samples: `game` is the game's own
// picture, shader for shader and sample for sample.
//
// Everything else is GF1's (edram.cpp, resolve.cpp, textures.cpp): the viewport, scissor, clears and the
// four resolves' rectangles follow the target's scale (Scale::Edge), the resolve's destination offsets
// (multiples of 32) times the scale, the product is as big as its scaled source and is read at its own
// scale (Product::own_scale: no reduced copy, whatever the reader's scale).
//
// WHAT READS THE ATLAS, AND WHETHER IT SCALES (every translated shader of the pack that uses the light
// matrices or the atlas's sampler, 155 in all; no other shader reads it):
//  1. PS_ShadowBlend / PS_ShadowBlendAlpha, 147 of the 152 that read it (the shadow_filter variant, G1b):
//     four taps at (0.75, 1, 0.5, 0.25) x count / 1280 UV, every immediate texel offset float2(0, 0). UV is
//     normalised, so the game's own filter reads the finer atlas as it is: the same width in the world
//     (count x 1/1280 of the cascade), a smoother edge, nothing to change. The variant takes its centre and
//     radius from the game's own tap coordinates and multiplies the radius by the constant that
//     Scene::FillVariantBlock sets from this class's scale (shadow_filter.h AtlasRadiusScale,
//     1 / scale): the soft filter keeps its width in ATLAS TEXELS, so its edge is 1/2 (2x) and 1/3 (3x) as
//     wide in the world. Its Gather taps read the host texture's own size (getTexture2DDimensions). With
//     pcss (G1c) the blocker search covers twice that radius and the kernel's floor (0.75 atlas texels) and cap
//     (twice the radius) follow the same constant, so the dense sampling and the sharpest edge stay in texels;
//     between them the kernel is in WORLD units (the sun's disc at the blockers' distance, through the light
//     matrix of the cascade the game picked: a0), so a finer atlas makes the contact sharper and leaves a tall
//     caster's penumbra where it is.
//  2. The same shaders of the car paint, the skinned metal and the breaking glass (5 of the 152, left out
//     of the variant): four taps at immediate texel offsets of (+-0.5, +-0.5) and the weights of a bilinear
//     2x2 block, frac(uv * size + offset - 0.5). The translator's tfetch2D divides an immediate offset by the
//     HOST texture's size (GetDimensions) and getWeights2D multiplies the UV by it, so the block is the host's
//     texels at any size, the same rule as the bloom's immediate offsets (bloom_gauss.h) but here it is the
//     right reading: the offsets mean half a texel. The depth falloff after it (exp2 of the squared
//     difference times gBounds, with gDepthBias, PS c80 and c81) is in depth units. So these edges are also
//     1/2 and 1/3 as wide at high and ultra, and nothing in them was written for 1280.
//  3. PS_ShadowFastBlend of the LOD city (xCityLOD, xCityGroundLOD): two taps, immediate offsets 0, the
//     second tap displaced by a literal in world units (c255) before the light matrix: scale free, the game's
//     width on a finer map; not in the variant.
//  4. PS_ImposterBlend of the tree imposters' collector (xShadowImposterCollector): the four rotated taps of
//     item 1, immediate offsets 0; not in the variant (its name is not PS_ShadowBlend): scale free, the
//     game's width on a finer map.
//
//  No texel size constant exists for the atlas: c62 fbSize is the screen's; c64-c87 (light matrices, planes,
//  boxes) map the world to UV of the whole atlas (a cascade is a quadrant of 0.5) and are scale free; the
//  1/1280 is a shader literal (item 1). The cascade pass's bias is its own: PA_SU_POLY_OFFSET (slope scaled,
//  so it follows the texel) plus a constant in depth units (and pipelines.cpp's shift where kD24S8 is kept
//  as D32F): CHECK for acne at ultra in the pictures.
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
//
//
//
//
//

#include <cstdint>
#include <string>

#include "settings/larecomp_settings.h"
#include <rex/xenos/format.h>
#include <rex/logging/log_category.h>

#include "cascade_fit.h"
#include "edram.h"
#include "live_text.h"
#include "side_views.h"

namespace mcla::gpu {

namespace {

namespace xe = rex::xenos;

constexpr uint16_t kPitch = 640;
constexpr uint8_t kSamples = 4;
constexpr uint16_t kDepthBase = 0;
constexpr uint32_t kDeclared = 640;  // the surface's declared width and height

bool Matches(const EdramKey& key, uint32_t size_bits) {
  // The depth identity of the four cascades and nothing else: the main view's depth and the other side
  // views' have other pitches or formats, and no colour target takes part.
  if (!key.depth || key.pitch != kPitch || key.samples != kSamples || key.reserved != 0 ||
      key.base_tiles != kDepthBase ||
      key.format != uint8_t(xe::DepthRenderTargetFormat::kD24S8)) {
    return false;
  }
  // The declared size, where it is known: any other size at this key is not this view.
  return size_bits == 0 || side_views::DeclaredSize(size_bits, kDeclared, kDeclared);
}

struct CascadeDensity {
  double far_sum = 0, x_sum = 0, y_sum = 0;
  unsigned count = 0;
};
thread_local std::array<CascadeDensity, 4> cascade_density{};
thread_local uint32_t density_texels = 0;

std::string Setting() {
  static LiveText text("mcla_gpu_shadow_resolution");  // the render thread does not read the cvar's string (live_text.h)
  return text.Get();
}

uint32_t HostSamples(Scale scale, uint32_t guest_samples) {
  // At the guest's size (or below it) the game's own 4; above it one, the only sample the resolve
  // reads (see the top).
  return scale.unit() || scale < Scale{} ? guest_samples : 1u;
}

}  // namespace

void BeginCascadeDensity(bool census, uint32_t texels) {
  const uint32_t next = census ? texels : 0;
  if (next != density_texels) cascade_density = {};
  density_texels = next;
}

void NoteCascadeDensity(unsigned index, float fitted_far, double half_width, double half_height) {
  if (!density_texels || index >= cascade_density.size()) return;
  auto& density = cascade_density[index];
  density.far_sum += fitted_far;
  density.x_sum += 200.0 * half_width / density_texels;
  density.y_sum += 200.0 * half_height / density_texels;
  if (++density.count == 120) {
    REXLOG_INFO("[shadow fit] cascade {} over {} fits: Far {:.2f} m, {:.2f} x {:.2f} cm per texel ({} texels)",
                index + 1, density.count, density.far_sum / density.count,
                density.x_sum / density.count, density.y_sum / density.count, density_texels);
    density = {};
  }
}

const SideViewRule kShadowRule = {
    .view = SideView::kShadow,
    .name = "sun shadows",
    .matches = Matches,
    .setting = Setting,
    // `auto` is game on Low, high on Mid and High (gpu_class.h).
    .effect = gpu_class::Effect::kShadowResolution,
    .host_samples = HostSamples,
};

}  // namespace mcla::gpu
