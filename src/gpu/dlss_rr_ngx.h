#pragma once

#include "dlss_rr_rules.h"

namespace mcla::gpu::rr {

// NGX probes its built-in DLSSD path when it starts. The player can switch
// Ray Reconstruction on live after the probe, without loading a menu-dependent plugin.
constexpr Facts NgxProbeFacts(bool files_ok, bool queried, bool supported, bool failed) {
  return {.build_has_rr = true, .files_ok = files_ok, .streamline_running = queried,
          .supported = supported, .failed = failed, .asked = queried};
}

template <typename Inputs>
auto NgxGuideImages(const Inputs& in) {
  const auto& g = in.guides;
  return std::array<const decltype(in.color)*, size_t(Buffer::kCount)>{
      &in.color, &in.output, &in.depth, &in.motion, &g.diffuse_albedo, &g.specular_albedo,
      &g.normal_roughness, &g.normals, &g.roughness, &g.specular_motion, &g.specular_hit_distance,
      &g.responsivity, &g.color_before_transparency};
}

// Use the validated Streamline tag plan to populate NVSDK_NGX_VK_DLSSD_Eval_Params.
// The caller supplies fresh parameters so tags absent this frame stay null.
template <typename Params, typename ResourceOf>
bool BindNgxGuides(Params& params, const TagPlan& plan, ResourceOf resource_of) {
  if (plan.verdict != Verdict::kOk) return false;
  for (uint32_t i = 0; i < plan.count; ++i) {
    const Tag& tag = plan.tags[i];
    auto* resource = resource_of(tag.source, tag.output_extent);
    if (!resource) return false;
    switch (tag.buffer) {
      case Buffer::kColorIn: params.pInColor = resource; break;
      case Buffer::kColorOut: params.pInOutput = resource; break;
      case Buffer::kDepth: params.pInDepth = resource; break;
      case Buffer::kMotion: params.pInMotionVectors = resource; break;
      case Buffer::kDiffuseAlbedo: params.pInDiffuseAlbedo = resource; break;
      case Buffer::kSpecularAlbedo: params.pInSpecularAlbedo = resource; break;
      case Buffer::kNormalRoughness:
      case Buffer::kNormals: params.pInNormals = resource; break;
      case Buffer::kRoughness: params.pInRoughness = resource; break;
      case Buffer::kSpecularMotion: params.pInMotionVectorsReflections = resource; break;
      case Buffer::kSpecularHitDistance: params.pInSpecularHitDistance = resource; break;
      case Buffer::kResponsivity: params.pInResponsivityMask = resource; break;
      case Buffer::kColorBeforeTransparency: params.pInColorBeforeTransparency = resource; break;
      case Buffer::kCount: return false;
    }
  }
  return true;
}

constexpr bool NgxFrameFits(const uint32_t (&render)[2], const uint32_t (&output)[2],
                            const uint32_t (&requested_render)[2],
                            const uint32_t (&requested_output)[2]) {
  return render[0] == requested_render[0] && render[1] == requested_render[1] &&
         output[0] == requested_output[0] && output[1] == requested_output[1];
}

}  // namespace mcla::gpu::rr
