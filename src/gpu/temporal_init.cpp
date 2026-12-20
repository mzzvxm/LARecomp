#include "temporal.h"

#include "backend.h"
#include "device.h"
#include "edram.h"
#include "frame.h"
#include "ray_regen.h"
#include "settings/larecomp_settings.h"
#include "xess_sr_policy.h"
#if defined(__APPLE__)
#include "temporal_metal.h"
#endif

namespace mcla::gpu {

void TemporalSystem::Initialize(Device& device, FrameRing& frames, HostPasses& passes,
                                PassTiming& pass_timing,
                                TextureCache& textures, ResolveCache& resolve,
                                EdramTargets& edram) {
  motion_.Initialize(passes, pass_timing);
  edram_ = &edram;
  device_ = &device;
  frames_ = &frames;
  passes_ = &passes;
  pass_timing_ = &pass_timing;
  textures_ = &textures;
  resolve_ = &resolve;
  // The upscaler runtimes, if this build has them: FidelityFX and DLSS (Streamline). A worker
  // thread of each loads its runtime and asks it what this PC can do; the menu lists what they
  // find. Nothing here waits for them. DLSS loads Streamline only when it is the saved choice (or
  // when it is chosen later: temporal_dlss.h).
  ffx_ = MakeFfxBackend();
  if (ffx_) {
    ffx_->Probe(device, frames);
  }
  dlss_ = MakeDlssBackend();
  if (dlss_) {
    dlss_->Probe(device, frames);
  }
#if defined(__APPLE__)
  metalfx_ = MakeMetalBackend(device);
  metalfx_->Probe(device, frames);
  metal_auto_hardware_ = ReadMetalAutoHardware(device.device());
  if (upscale_modes::Lower(larecomp::settings::mcla_gpu_upscaler.Get()) == "metalfx" &&
      upscale_modes::Lower(larecomp::settings::mcla_gpu_metalfx_mode.Get()) == "auto") {
    uint32_t guest[2] = {kAssumedScreenWidth, kAssumedScreenHeight};
    if (!GuestFrameSize(guest, /*quiet=*/true)) {
      guest[0] = kAssumedScreenWidth;
      guest[1] = kAssumedScreenHeight;
    }
    InitializeMetalAutoChoice(edram_->resolution_scale(), guest);
  }
  { const auto status = metalfx_->Status();
    PublishMetalFxAvailability(true, status.state == BackendState::kAvailable, status.metalfx_modes); }
#endif
#if defined(_WIN32)
  xess_probe_enabled_ = XeSSSrProbeEnabled(true);
#else
  xess_probe_enabled_ = XeSSSrProbeEnabled(false);
#endif
  if (ActiveBackend() == Backend::kD3D12 &&
      SkipAutomaticXess(larecomp::settings::debug_menu.Get(), larecomp::settings::mcla_test_skip_xess_defaults.Get()))
    xess_probe_enabled_ = false;
  if (xess_probe_enabled_) UpdateXeSSProbe();
  // AMD FSR Ray Regeneration: the card's vendor, name and the Windows build are noted first (the pause menu lists the AMD FSR RAY REGENERATION row only on a Radeon RX 9000 series card on Windows 11), and the runtime is opened here only where the debug cvar or the row asks for it and
  // the device is a Radeon on Direct3D 12 (never on any other PC); a row that leaves OURS later opens it live (the plan: ray_regen_plan.h).
  rayregen::NoteDevice(uint32_t(device.description().vendor), ActiveBackend() == Backend::kD3D12, device.description().name, WindowsBuildNumber());
  rayregen::StartIfWanted(device, frames);
}

}  // namespace mcla::gpu
