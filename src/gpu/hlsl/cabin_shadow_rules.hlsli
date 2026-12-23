#ifndef LARECOMP_CABIN_SHADOW_RULES_HLSLI
#define LARECOMP_CABIN_SHADOW_RULES_HLSLI

// Shared by the shaders, the host and the CPU test.
#ifdef __cplusplus
#include <cstdint>
namespace mcla::gpu::cabin_shadow {
using uint = uint32_t;
#define CABIN_RULE constexpr
#else
#define CABIN_RULE static
#endif

CABIN_RULE const uint kCabinMarch = 1u;
CABIN_RULE const uint kCabinMap = 2u;
CABIN_RULE const uint kCabinRt = 3u;
CABIN_RULE const uint kCabinFill = 4u;
CABIN_RULE const uint kCabinOwnCar = 5u;
CABIN_RULE const uint kCabinRtFlag = 1u << 2;
CABIN_RULE const uint kCabinCityRtFlag = 1u << 20;
CABIN_RULE const uint kCabinApplyIdShift = 9u;
// Bits 0–2 of the depth already carry the vehicle flag and the normal's source sample.
CABIN_RULE const uint kCabinDepthBit = 1u << 3;

#ifdef __cplusplus
constexpr uint CabinMode(int mode) {
  return mode >= 0 && mode <= int(kCabinOwnCar) ? uint(mode) : kCabinOwnCar;
}

constexpr bool CabinContactView(bool game_camera, bool scripted_cabin, int rendered_rig) {
  return game_camera ? rendered_rig == 1 : scripted_cabin;
}

constexpr uint CabinContactPlayerId(bool interior, bool car_valid, uint player_id) {
  return interior && car_valid && player_id >= 1u && player_id <= 23u ? player_id : 0u;
}

constexpr uint CabinPlayerId(int rendered_rig, bool car_valid, uint player_id) {
  return CabinContactPlayerId(rendered_rig == 1, car_valid, player_id);
}

constexpr uint CabinSourceMode(uint mode) {
  return mode <= kCabinRt || mode == kCabinOwnCar ? mode : 0u;
}

constexpr bool CabinTraceCarSun(uint mode) {
  return mode == kCabinRt || mode == kCabinOwnCar;
}
#endif

CABIN_RULE uint CabinMarkDepth(uint depth, uint player_id_mask, uint stencil_id) {
  if (player_id_mask == 0u || stencil_id == 0u || stencil_id >= 24u) {
    return depth;
  }
  return (depth & ~kCabinDepthBit) | ((player_id_mask & (1u << stencil_id)) != 0u ? kCabinDepthBit : 0u);
}

CABIN_RULE bool CabinMarkedDepth(uint depth) {
  const uint mask = kCabinDepthBit | 1u;
  return (depth & mask) == mask;
}

// Traffic under-car probes use vehicle depth but must leave the player's car
// to PLAYER CAR SHADOWS. The mark is meaningful only when the host says it wrote it.
CABIN_RULE bool CabinUnderVehicleCaster(uint depth, bool player_depth_tagged) {
  return (depth & 1u) != 0u && !(player_depth_tagged && CabinMarkedDepth(depth));
}

CABIN_RULE bool CabinCheckMarch(uint mode, uint depth) {
  return (mode == kCabinMarch || mode == kCabinOwnCar) && CabinMarkedDepth(depth);
}

CABIN_RULE bool CabinSkipMap(uint mode, uint depth, bool map_debug_view) {
  return (mode == kCabinMap || mode == kCabinOwnCar) && CabinMarkedDepth(depth) && !map_debug_view;
}

CABIN_RULE uint CabinSunMask(uint flags, uint depth, uint rays, uint player_parts) {
  return (flags & kCabinRtFlag) != 0u && CabinMarkedDepth(depth) ? rays & ~player_parts : rays;
}

CABIN_RULE uint CabinCitySunMask(uint flags, uint depth, uint rays, uint player_parts) {
  return (flags & kCabinCityRtFlag) != 0u && CabinMarkedDepth(depth) ? rays & ~player_parts : rays;
}

// A dented car's traced rays. The structure of the player's car holds its undamaged shape, so a ray from a dented surface
// starts inside it and the car shadows its own dents. While the car's shadow map (which follows the dents) is there, the rays
// from the car's own pixels leave the player's parts out; the map gives that shadow (car_shadow_map_rules.h SkipOwnCarRays).
CABIN_RULE uint DentSunMask(bool skip, bool own_pixel, uint rays, uint player_parts) {
  return skip && own_pixel ? rays & ~player_parts : rays;
}

CABIN_RULE uint CabinApplyId(uint sample_and_lookup) {
  return (sample_and_lookup >> kCabinApplyIdShift) & 31u;
}

CABIN_RULE float CabinFillVisibility(float visibility, uint player_id, uint stencil_id) {
  // Restore 75% of the removed sun. A fully lit pixel keeps the same visibility.
  return player_id != 0u && stencil_id == player_id ? visibility + 0.75f * (1.0f - visibility) : visibility;
}

#ifdef __cplusplus
}  // namespace mcla::gpu::cabin_shadow
#endif
#undef CABIN_RULE
#endif
