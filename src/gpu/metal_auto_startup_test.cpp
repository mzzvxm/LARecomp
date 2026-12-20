#include <cstdio>

#include "settings/generated/settings_gpu.h"
#include "temporal_backend.h"

using namespace mcla::gpu;

int main() {
  using namespace larecomp::settings;
  if (!mcla_gpu_upscaler.SetText(rex::SettingLayer::kFile, "metalfx").has_value() ||
      !mcla_gpu_metalfx_mode.SetText(rex::SettingLayer::kFile, "auto").has_value()) return 1;
  PublishMetalFxAvailability(true, true);
  PublishMetalFxStartupSizingMode(UpscaleMode::kQuality);
  const auto initial = GetUpscalerAvailability();
  if (initial.metalfx_auto_chosen || MetalFxAutoFpsLimit(60) != 60 ||
      SavedUpscaleMode(Upscaler::kMetalFx) != UpscaleMode::kNativeAa) return 2;
  // GetStartUpscale is the real first-scene entry used by EdramTargets.
  const StartUpscale start = GetStartUpscale();
  if (!start.decided || !start.runs || start.upscaler != Upscaler::kMetalFx ||
      start.mode != UpscaleMode::kQuality) return 3;
  if (GetUpscalerAvailability().metalfx_auto_chosen || MetalFxAutoFpsLimit(60) != 60)
    return 4;
  PublishMetalFxAutoMode(UpscaleMode::kQuality);
  PublishMetalFxAutoFps(30);
  const auto committed = GetUpscalerAvailability();
  if (!committed.metalfx_auto_chosen || committed.metalfx_auto_mode != UpscaleMode::kQuality ||
      MetalFxAutoFpsLimit(60) != 30) return 5;
  std::puts("PASS: startup sizing is private until the running mode and cap are published");
  return 0;
}
