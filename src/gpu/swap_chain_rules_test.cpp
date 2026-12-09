#include "frame_generation_switch.h"
#include "swap_chain_rules.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace {

std::string_view FunctionBody(std::string_view source, std::string_view signature) {
  const auto start = source.find(signature);
  if (start == std::string_view::npos) return {};
  return source.substr(start, source.find("\n}", start) - start);
}

bool Before(std::string_view body, std::string_view first, std::string_view second) {
  const auto end = body.find(second);
  return end != std::string_view::npos && body.find(first) < end;
}

}  // namespace

int main(int argc, char** argv) {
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

  using namespace mcla::gpu;
  using enum FrameGenerationProvider;
  using Change = FrameGenerationChange;
  check(ReadFrameGenerationProvider("fsr31") == kFsr &&
        ReadFrameGenerationProvider("dlss") == kDlss &&
        ReadFrameGenerationProvider("xess") == kXeSS &&
        ReadFrameGenerationProvider("off") == kOff,
        "the renderer routes each saved provider choice");
  for (const auto from : {kFsr, kDlss, kXeSS}) {
    for (const auto to : {kOff, kFsr, kDlss, kXeSS}) {
      if (from == to) continue;
      check(ChooseFrameGenerationTransition(to, true,
                {{to, false, Change::kOn}, {from, true, Change::kNone}}) == FrameGenerationTransition{},
            "a provider waiting to wind down or park keeps the chain");
      check(ChooseFrameGenerationTransition(to, true,
                {{to, false, Change::kOn}, {from, true, Change::kOff}}) ==
                FrameGenerationTransition{from, Change::kOff},
            "the old owner releases the chain before any new owner can start");
      check(ChooseFrameGenerationTransition(to, true, {{to, false, Change::kOn}}) ==
                (to == kOff ? FrameGenerationTransition{}
                            : FrameGenerationTransition{to, Change::kOn}),
            "the new provider can start at a later boundary with the chain free");
    }
  }
  check(ChooseFrameGenerationTransition(kDlss, true,
            {{kFsr, false, Change::kOn}, {kDlss, false, Change::kOn}}) ==
            FrameGenerationTransition{kDlss, Change::kOn},
        "a setting change between polls selects only the current request");
  check(ChooseFrameGenerationTransition(kDlss, false, {{kDlss, false, Change::kOn}}) ==
            FrameGenerationTransition{}, "a missing chain must recover before activation");
  check(!FrameGenerationChainReady(true, true, false) &&
        !FrameGenerationChainReady(false, true, true) &&
        FrameGenerationChainReady(true, true, true) && FrameGenerationChainReady(true, false, false),
        "DLSS needs a working wrapped chain on D3D12 and a working chain on Vulkan");

  const auto dir = argc > 1 ? std::filesystem::path(argv[1])
                            : std::filesystem::path(__FILE__).parent_path();
  const std::ifstream input(dir / "renderer.cpp");
  const std::string source(std::istreambuf_iterator<char>{input.rdbuf()}, {});
  const auto open = FunctionBody(source, "Renderer::OpenFrameList()");
  const auto idle = FunctionBody(source, "void Renderer::OnIdle()");
  const auto present = FunctionBody(source, "void Renderer::ExecutePresent(PresentSource");
  const auto recover = FunctionBody(source, "bool Renderer::RecoverSwapChain()");
  const auto force_loss = FunctionBody(source, "bool Renderer::MaybeForceSwapChainLoss()");
  const auto switch_fsr = FunctionBody(source, "bool Renderer::SwitchFrameGeneration(");
  const auto switch_dlss = FunctionBody(source, "bool Renderer::SwitchDlssFrameGeneration(");
  check(Before(open, "ApplySwapChainSettings();", "frames_.Begin()"), "frame open applies settings");
  check(Before(idle, "ApplySwapChainSettings();", "ExecutePresent(PresentSource::kIdle)"),
        "idle applies settings before its present");
  check(Before(present, "StartsSwapChainBoundaryAtPresent(", "ApplySwapChainSettings();") &&
            Before(present, "ApplySwapChainSettings();", "swap_chain_.empty()"),
        "present uses its boundary gate before checking for an empty chain");
  check(Before(recover, "FrameGenerationWindowHidden()", "FrameGeneration::PauseScope") &&
            Before(recover, "fg_.PacerStopPending()", "FrameGeneration::PauseScope"),
        "recovery checks window visibility and a pending pacer stop before parking");
  const auto recreate = recover.find("swap_chain_.Recreate(");
  const auto recreate_end = recover.find(';', recreate);
  const auto replaced = recover.find("latency_change.Replaced(swap_chain_);");
  check(recreate_end != std::string_view::npos && replaced != std::string_view::npos &&
            recreate_end < replaced &&
            recover.find_first_not_of(" \t\r\n", recreate_end + 1) == replaced,
        "recovery reports every recreation result to latency, including a missing chain");
  constexpr std::string_view park = "FrameGeneration::PauseScope pause(fg_, /*require_parked=*/true);";
  check(Before(recover, park, "if (!pause)") && Before(recover, "if (!pause)", "swap_chain_.Recreate("),
        "recovery requires the pacer to park before recreating the chain");
  check(Before(force_loss, park, "if (!pause)") &&
            Before(force_loss, "if (!pause)", "swap_chain_.ReleaseNativeChain()"),
        "forced loss requires the pacer to park before releasing the chain");
  check(Before(force_loss, "if (dlssg_.active())", "swap_chain_.ReleaseNativeChain()"),
        "forced loss skips the DLSS frame-generation proxy chain");
  check(Before(switch_fsr, park, "if (!pause)") &&
        Before(switch_fsr, "if (!pause)", "swap_chain_.RecreateOn("),
        "FSR defers the ownership switch when the pacer did not park");
  check(Before(switch_dlss, "if (on && !FrameGenerationChainReady(", "swap_chain_.SetFactoryWrapper(nullptr)") &&
        Before(switch_dlss, "swap_chain_.SetFactoryWrapper(nullptr)", "dlssg_.CompleteSwitch("),
        "a refused DLSS wrapper tries the plain chain before publishing the result");

  std::printf("swap chain rules: %d checks, %d failed\n", checks, failed);
  return failed != 0;
}
