#pragma once

#include "present_rules.h"

#include <cstdint>
#include <initializer_list>
#include <string_view>

namespace mcla::gpu {

enum class FrameGenerationProvider : uint8_t { kOff, kFsr, kDlss, kXeSS, kMetalFx };
enum class FrameGenerationChange : uint8_t { kNone, kOn, kOff };

constexpr bool XessDisplayAllowed(PresentTopology topology) {
  return topology != PresentTopology::kCrossAdapter;
}

constexpr FrameGenerationChange ChooseXessChange(bool active, bool selected, bool failed,
                                                  bool exclusive, bool hidden, PresentTopology topology) {
  const bool wanted = selected && !failed && !exclusive && XessDisplayAllowed(topology);
  if (active && !wanted) return FrameGenerationChange::kOff;
  if (!active && wanted && !hidden) return FrameGenerationChange::kOn;
  return FrameGenerationChange::kNone;
}

constexpr FrameGenerationProvider ReadFrameGenerationProvider(std::string_view setting) {
  if (setting == "fsr31") return FrameGenerationProvider::kFsr;
  if (setting == "dlss") return FrameGenerationProvider::kDlss;
  if (setting == "xess") return FrameGenerationProvider::kXeSS;
  if (setting == "metalfx") return FrameGenerationProvider::kMetalFx;
  return FrameGenerationProvider::kOff;
}

struct FrameGenerationRequest {
  FrameGenerationProvider provider;
  bool active;
  FrameGenerationChange change;
};

struct FrameGenerationTransition {
  FrameGenerationProvider provider = FrameGenerationProvider::kOff;
  FrameGenerationChange change = FrameGenerationChange::kNone;
  constexpr bool operator==(const FrameGenerationTransition&) const = default;
};

// An active provider keeps the chain until its own off transition is ready.
// The next provider can start at a later boundary, on a usable plain chain.
constexpr FrameGenerationTransition ChooseFrameGenerationTransition(
    FrameGenerationProvider requested, bool chain_ready,
    std::initializer_list<FrameGenerationRequest> providers) {
  bool owned = false;
  for (const auto& provider : providers) {
    if (!provider.active) continue;
    if (provider.change == FrameGenerationChange::kOff) {
      return {provider.provider, FrameGenerationChange::kOff};
    }
    owned = true;
  }
  if (!chain_ready || owned || requested == FrameGenerationProvider::kOff) return {};
  for (const auto& provider : providers) {
    if (provider.provider == requested && provider.change == FrameGenerationChange::kOn) {
      return {requested, FrameGenerationChange::kOn};
    }
  }
  return {};
}

// Vulkan interposes device functions and needs no DXGI factory wrapper.
constexpr bool FrameGenerationChainReady(bool created, bool needs_wrapper, bool wrapped) {
  return created && (!needs_wrapper || wrapped);
}

constexpr bool XellHandoverRequested(bool proxy, bool guest_started, bool requested = true,
                                     bool fixed_step = false, bool failed = false) {
  return proxy && guest_started && requested && !fixed_step && !failed;
}

constexpr bool KeepXellChainDrain(bool draining, bool pending) {
  return draining && pending;
}

}  // namespace mcla::gpu
