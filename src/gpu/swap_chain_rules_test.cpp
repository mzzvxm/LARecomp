#include "swap_chain_rules.h"

#include <cstdio>
#include <string>

int main() {
  using mcla::gpu::ShouldRebuildSwapChain;
  using mcla::gpu::SwapChainState;

  int checks = 0;
  int failed = 0;
  const auto check = [&](bool ok, const char* what) {
    ++checks;
    if (!ok) {
      ++failed;
      std::printf("FAILED: %s\n", what);
    }
  };

  const SwapChainState current{1280, 720, 1, 1, 3, 1, 1};
  check(!ShouldRebuildSwapChain(current, current, false), "same-size window notification skips");
  const struct {
    uint32_t SwapChainState::*field;
    const char* name;
  } changes[] = {
      {&SwapChainState::width, "width"},
      {&SwapChainState::height, "height"},
      {&SwapChainState::format, "format"},
      {&SwapChainState::color_space, "color space"},
      {&SwapChainState::buffer_count, "buffer count"},
      {&SwapChainState::present_mode, "present mode"},
      {&SwapChainState::flags, "creation flags"},
  };
  for (const auto& change : changes) {
    SwapChainState requested = current;
    ++(requested.*change.field);
    check(ShouldRebuildSwapChain(current, requested, false), change.name);
  }

  SwapChainState resized = current;
  resized.width = 1920;
  resized.height = 1080;
  check(ShouldRebuildSwapChain(current, resized, false), "resize changes both dimensions");
  check(!ShouldRebuildSwapChain(resized, resized, false), "duplicate request after resize skips");
  check(ShouldRebuildSwapChain(resized, resized, true), "backend failure forces recovery at the same size");
  check(ShouldRebuildSwapChain(current, resized, true), "backend failure and resize still rebuild");

  bool lost = true;
  bool recovery_succeeds = false;
  bool hdr_loses_chain = false;
  std::string calls;
  const auto apply_boundary = [&] {
    calls.clear();
    return mcla::gpu::ApplySwapChainBoundary(
        [&] { return lost; },
        [&] {
          calls += 'R';
          lost = !recovery_succeeds;
          return recovery_succeeds;
        },
        [&] {
          calls += 'H';
          lost = hdr_loses_chain;
          return false;
        },
        [&] {
          calls += 'F';
          return true;
        });
  };
  check(!apply_boundary() && calls == "R", "a deferred or failed recovery owns the boundary");
  recovery_succeeds = true;
  check(apply_boundary() && calls == "R", "a successful recovery leaves pending settings for later");
  check(apply_boundary() && calls == "HF", "the next boundary applies HDR before frame generation");
  hdr_loses_chain = true;
  check(!apply_boundary() && calls == "H", "HDR losing the chain defers frame generation");
  using mcla::gpu::StartsSwapChainBoundaryAtPresent;
  check(StartsSwapChainBoundaryAtPresent(false, true), "guest present without a list starts a boundary");
  check(!StartsSwapChainBoundaryAtPresent(true, true), "guest frame with an open list applied settings");
  check(!StartsSwapChainBoundaryAtPresent(false, false), "idle present reuses the idle boundary");

  std::printf("swap chain rules: %d checks, %d failed\n", checks, failed);
  return failed != 0;
}
