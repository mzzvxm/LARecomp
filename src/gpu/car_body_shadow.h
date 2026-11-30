#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "ao_push.h"
#include "car_body_shadow_rules.h"
#include "host_passes.h"
#include "temporal_math.h"

namespace mcla::gpu {

class Device;
class PassTiming;
class UploadRing;

namespace car_body_shadow {

struct Body {
  Box box;
  uint32_t decal_key;
  bool owned;
};

struct Settings {
  bool player;
  bool other;
  bool skip;
  bool Active() const { return (player || other) && !skip; }
};

Settings ReadSettings();

class Pass {
 public:
  void BeginFrame();
  void ListPrecache(Device& device, HostPasses& passes);
  void Shutdown(HostPasses& passes);
  bool active() const { return settings_.Active(); }
  bool checks_decals() const { return active() || settings_.skip; }
  bool SkipDecal(uint32_t key);
  uint32_t Record(Device& device, HostPasses& passes, UploadRing& upload, PassTiming& timing,
                  plume::RenderCommandList& list, uint32_t frame_slot, const AoPush& base,
                  const temporal::Mat4& view_inverse, const Vec3& to_sun, uint32_t stencil, uint32_t material,
                  uint32_t traced_car_sun, float traced_sky_range,
                  uint32_t width, uint32_t height, bool multisampled);
  void Applied(bool applied) { applied_ = applied; }

 private:
  bool PrepareShaders(HostPasses& passes);
  std::unique_ptr<plume::RenderPipeline> MakePipeline(Device& device, uint32_t variant);
  bool EnsurePipeline(Device& device, HostPasses& passes, bool multisampled);

  Settings settings_{};
  bool applied_ = false;
  bool listed_ = false;
  HostImage visibility_;
  std::unique_ptr<plume::RenderPipelineLayout> layout_;
  std::unique_ptr<plume::RenderShader> vertex_;
  std::unique_ptr<plume::RenderShader> pixel_[2];
  std::unique_ptr<plume::RenderPipeline> pipeline_[2];
  std::vector<Body> bodies_;
  std::vector<DecalCoverage> coverage_;
};

}  // namespace car_body_shadow

namespace car_model_walk {
void ReadBodyShadows(const car_body_shadow::Settings& settings, const car_body_shadow::Vec3& eye,
                     std::vector<car_body_shadow::Body>& bodies);
}
}  // namespace mcla::gpu
