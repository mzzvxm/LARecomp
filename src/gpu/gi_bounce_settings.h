#pragma once
// The screen-space paths in ao.cpp (PlanGi) and scene.cpp (the light pass) read all four group switches live as a bit mask.
// The ray traced half reads the same four settings in rt_world_frame.cpp (EmitterGroupsNow); gi_bounce_carrier_test.cpp holds that the two read the same ones.

#include "gi_bounce_carrier.h"
#include "settings/larecomp_settings.h"

namespace mcla::gpu::gi_bounce {

inline uint32_t GroupsNow() {
  namespace st = ::larecomp::settings;
  re::Switches s;
  s.headlights = st::mcla_gpu_gi_bounce_headlights.Get();
  s.neon = st::mcla_gpu_gi_bounce_neon.Get();
  s.rear = st::mcla_gpu_gi_bounce_rear.Get();
  s.other = st::mcla_gpu_gi_bounce_other.Get();
  return re::MaskOf(s);
}

}  // namespace mcla::gpu::gi_bounce
