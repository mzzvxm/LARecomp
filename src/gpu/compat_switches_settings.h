#pragma once
// The D3D12 comparison switches (compat_switches.h) as the settings and the running backend give
// them.

#include "backend.h"
#include "compat_switches.h"
#include "settings/larecomp_settings.h"

namespace mcla::gpu::compat {

inline D3D12Switches SetD3D12() {
  return {larecomp::settings::mcla_gpu_d3d12_own_memory.Get(),
          larecomp::settings::mcla_gpu_d3d12_no_mips.Get(),
          larecomp::settings::mcla_gpu_d3d12_static_depth_bias.Get(),
          larecomp::settings::mcla_gpu_discard_new_targets.Get()};
}

inline D3D12Switches RunningD3D12() {
  return EffectiveD3D12(SetD3D12(), larecomp::settings::mcla_gpu_d3d12_compare_all.Get(),
                        ActiveBackend() == Backend::kD3D12);
}

}  // namespace mcla::gpu::compat
