#include "hlsl/cabin_shadow_rules.hlsli"

#include <cstdio>
#include <initializer_list>

namespace cs = mcla::gpu::cabin_shadow;

int main() {
  int checks = 0;
  int failures = 0;
  const auto check = [&](bool ok, const char* rule) {
    ++checks;
    if (!ok) {
      ++failures;
      std::fprintf(stderr, "%s\n", rule);
    }
  };

  for (int mode = -1; mode <= 6; ++mode) {
    check(cs::CabinMode(mode) == unsigned(mode < 0 || mode > 5 ? 5 : mode), "mode range and fallback");
    if (mode >= 0) {
      check(cs::CabinSourceMode(unsigned(mode)) == unsigned(mode <= 3 || mode == 5 ? mode : 0), "only source modes affect history");
      check(cs::CabinTraceCarSun(unsigned(mode)) == (mode == 3 || mode == 5), "car ray excludes the player's car in both RT modes");
    }
  }
  check(cs::kCabinMarch == 1u && cs::kCabinMap == 2u && cs::kCabinRt == 3u && cs::kCabinFill == 4u && cs::kCabinOwnCar == 5u, "debug menu mode values");
  check(cs::CabinPlayerId(1, true, 9u) == 9u, "a redrawn paused cockpit keeps the current player ID");
  check(cs::CabinPlayerId(-1, true, 9u) == 0u, "a photo camera can replace the cockpit rig");
  for (const int rendered_rig : {-1, 0, 1, 2, 3, 6}) {
    check(cs::CabinContactView(true, false, rendered_rig) == (rendered_rig == 1), "game camera uses its rendered rig");
    check(cs::CabinContactView(false, true, rendered_rig), "scene camera inside uses its final position");
    check(!cs::CabinContactView(false, false, rendered_rig), "an exterior scene camera can replace the cockpit rig");
    for (const bool valid : {false, true}) {
      for (const unsigned id : {0u, 1u, 9u, 23u, 24u}) {
        const unsigned expected = rendered_rig == 1 && valid && id > 0u && id < 24u ? id : 0u;
        check(cs::CabinPlayerId(rendered_rig, valid, id) == expected, "current valid player only in the rendered cockpit view");
        check(cs::CabinContactPlayerId(true, valid, id) == (valid && id > 0u && id < 24u ? id : 0u), "only a current valid player can tag receivers");
        check(cs::CabinContactPlayerId(false, valid, id) == 0u, "outside cameras don't tag cabin receivers");
      }
    }
  }
  for (unsigned bits = 0; bits < 16u; ++bits) {
    check(cs::CabinMarkDepth(bits, 0u, 9u) == bits, "depth bits stay identical when off");
    check(cs::CabinMarkDepth(bits, 9u, 0u) == bits, "world depth bits stay identical");
    check(cs::CabinMarkDepth(bits, 1u << 9u, 9u) == (bits | 8u), "the mask sets bit 3 for a player body ID");
    check(cs::CabinMarkDepth(bits, 1u << 9u, 5u) == (bits & ~8u), "another vehicle always clears its bit 3");
    const bool tagged = (bits & 9u) == 9u;
    check(cs::CabinMarkedDepth(bits) == tagged, "both the car and player bits must be set");
    check(cs::CabinSunMask(4u, bits, 0x15u, 0x5u) == (tagged ? 0x10u : 0x15u), "sun excludes player body and tyres, retains other cars");
    check(cs::CabinSunMask(2u, bits, 0x15u, 0x5u) == 0x15u, "RT mode bit required");
    check(cs::DentSunMask(true, true, 0x15u, 0x5u) == 0x10u, "a dented car's own pixel leaves the player's parts out, keeps other cars");
    check(cs::DentSunMask(false, true, 0x15u, 0x5u) == 0x15u, "an undamaged car traces as before");
    check(cs::DentSunMask(true, false, 0x15u, 0x5u) == 0x15u, "the road and other cars still see a dented player car");
    check(cs::CabinCitySunMask(cs::kCabinCityRtFlag, bits, 0x35u, 0x5u) == (tagged ? 0x30u : 0x35u), "city ray retains the world and traffic");
    check(cs::CabinCitySunMask(0u, bits, 0x35u, 0x5u) == 0x35u, "city ray mask stays intact outside the cabin mode");
    for (unsigned mode = 0; mode <= 5; ++mode) {
      check(cs::CabinCheckMarch(mode, bits) == ((mode == 1 || mode == 5) && tagged), "march checks blockers on tagged receivers in both march modes");
      check(cs::CabinSkipMap(mode, bits, false) == ((mode == 2 || mode == 5) && tagged), "map skips tagged receivers in both map modes");
      check(!cs::CabinSkipMap(mode, bits, true), "map debug view shows the raw map term");
    }
  }
  const unsigned player_depth_mask = (1u << 1u) | (1u << 4u) | (1u << 5u) | (1u << 6u) | (1u << 7u);
  for (const unsigned player_id : {1u, 4u, 5u, 6u, 7u}) {
    const unsigned marked = cs::CabinMarkDepth(1u, player_depth_mask, player_id);
    check(cs::CabinMarkedDepth(marked), "player body and wheel-proxy IDs receive the player depth mark");
    check(!cs::CabinUnderVehicleCaster(marked, true), "traffic under-car probes reject every player depth ID");
    check(cs::CabinUnderVehicleCaster(marked, false), "the mark is ignored when the host says this frame did not tag it");
  }
  const unsigned traffic = cs::CabinMarkDepth(1u, player_depth_mask, 8u);
  check(!cs::CabinMarkedDepth(traffic) && cs::CabinUnderVehicleCaster(traffic, true),
        "an untagged traffic stencil ID remains an eligible under-car caster");
  check(cs::CabinMarkDepth(1u, player_depth_mask, 24u) == 1u, "out-of-range stencil IDs do not shift into the player mark");
  for (unsigned id = 0; id < 24u; ++id) {
    check(cs::CabinApplyId(0xabcd0103u | (id << 9)) == id, "no collision with the sample or game's car sun lookup");
  }
  check(cs::CabinFillVisibility(0.0f, 9u, 9u) == 0.75f, "fully shadowed player pixel");
  check(cs::CabinFillVisibility(0.5f, 9u, 9u) == 0.875f, "partially shadowed player pixel");
  check(cs::CabinFillVisibility(1.0f, 9u, 9u) == 1.0f, "fully lit player pixel");
  check(cs::CabinFillVisibility(0.0f, 9u, 5u) == 0.0f, "another vehicle stays shadowed");
  check(cs::CabinFillVisibility(0.0f, 0u, 0u) == 0.0f, "disabled on pixels without a vehicle");

  std::printf("cabin shadow: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
