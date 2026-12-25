#include "frame_generation_ffx_rules.h"
#include "frame_generation_switch.h"
#include "fg_xess_status.h"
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

  using mcla::gpu::PresentTopology;
  check(mcla::gpu::SwapChainBuffers(2, false) == 3, "a chain has one buffer more than the frames in flight");
  check(mcla::gpu::SwapChainBuffers(2, true) == 4, "holding two back buffers at once takes one more");
  check(mcla::gpu::XessDisplayAllowed(PresentTopology::kSameAdapter), "XeSS allows same-adapter display");
  check(!mcla::gpu::XessDisplayAllowed(PresentTopology::kCrossAdapter), "XeSS refuses cross-adapter display");
  check(mcla::gpu::XessDisplayAllowed(PresentTopology::kUnknown), "XeSS allows unknown display topology");
  using mcla::gpu::FrameGenerationChange;
  using mcla::gpu::ChooseXessChange;
  check(ChooseXessChange(false, true, false, false, false, PresentTopology::kSameAdapter) == FrameGenerationChange::kOn,
        "same-adapter display starts XeSS");
  check(ChooseXessChange(true, true, false, false, false, PresentTopology::kCrossAdapter) == FrameGenerationChange::kOff,
        "moving to another adapter retires XeSS");
  check(ChooseXessChange(false, true, false, false, false, PresentTopology::kUnknown) == FrameGenerationChange::kOn,
        "unknown topology permits starting XeSS");
  check(ChooseXessChange(true, true, false, false, false, PresentTopology::kUnknown) == FrameGenerationChange::kNone,
        "a running proxy stays active when topology becomes unknown");
  check(ChooseXessChange(false, true, false, false, true, PresentTopology::kSameAdapter) == FrameGenerationChange::kNone,
        "a hidden window delays XeSS");
  using mcla::gpu::XessFgReason;
  using mcla::gpu::XessProxyFailure;
  for (auto failure : {XessProxyFailure::kRebuild, XessProxyFailure::kPresent, XessProxyFailure::kHdr,
                       XessProxyFailure::kSuspend, XessProxyFailure::kPacing, XessProxyFailure::kMultiplier,
                       XessProxyFailure::kProxyLost, XessProxyFailure::kDrain, XessProxyFailure::kInstall,
                       XessProxyFailure::kRecreate}) {
    mcla::gpu::XessFgStatus status;
    status.SetProbe(XessFgReason::kReady, 4, 4);
    status.RefuseFailure(failure, false);
    check(status.Read().capability == XessFgReason::kReady &&
          status.Read().reason == mcla::gpu::XessProxyFailureReason(failure, false),
          "renderer refusal seam keeps capability and reports its reason");
    status.ClearAttempt();
    check(status.Read().reason == XessFgReason::kReady && status.Read().maximum == 4,
          "renderer refusal seam allows retry after deselection");
    status.RefuseFailure(failure, true);
    status.ClearAttempt();
    check(status.Read().reason == XessFgReason::kDeviceLost, "device loss cannot be cleared into readiness");
  }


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

  // One row per way Plume's Vulkan constructor can end: the whole of it, with a surface and a picked
  // format, or one of its early returns (plume_vulkan.cpp, VulkanSwapChain::VulkanSwapChain).
  using mcla::gpu::SwapChainUnusable;
  struct VulkanEnd {
    const char* what;
    bool surface_is_null;
    bool format_is_undefined;
    bool unusable;
  };
  const VulkanEnd vulkan_ends[] = {
      {"a Vulkan chain whose constructor finished is kept", false, false, false},
      {"a Vulkan chain with no surface from the window system is refused", true, true, true},
      {"a Vulkan chain whose surface support query failed is refused", false, true, true},
      {"a Vulkan chain whose queue cannot present is refused", false, true, true},
      {"a Vulkan chain with no known alpha compositing mode is refused", false, true, true},
      {"a Vulkan chain whose surface lists no format of the requested kind is refused", false, true, true},
      {"a Vulkan chain with no surface is refused even if a format was picked", true, false, true},
  };
  for (const VulkanEnd& end : vulkan_ends) {
    check(SwapChainUnusable(true, end.surface_is_null, end.format_is_undefined) == end.unusable, end.what);
    // Direct3D 12 and Metal chains have no Vulkan surface or format to look at: the rule never applies.
    check(!SwapChainUnusable(false, end.surface_is_null, end.format_is_undefined),
          "a chain of another backend is never refused by the Vulkan rule");
  }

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
        ReadFrameGenerationProvider("metalfx") == kMetalFx &&
        ReadFrameGenerationProvider("off") == kOff,
        "the renderer routes each saved provider choice");
  for (const auto from : {kFsr, kDlss, kXeSS, kMetalFx}) {
    for (const auto to : {kOff, kFsr, kDlss, kXeSS, kMetalFx}) {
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
  for (const auto owner : {kFsr, kDlss, kXeSS, kMetalFx}) {
    check(ChooseFrameGenerationTransition(kOff, false, {{owner, true, Change::kOff}}) ==
              FrameGenerationTransition{owner, Change::kOff},
          "an active owner can switch off with an empty chain");
  }
  check(!FrameGenerationChainReady(true, true, false) &&
        !FrameGenerationChainReady(false, true, true) &&
        FrameGenerationChainReady(true, true, true) && FrameGenerationChainReady(true, false, false),
        "DLSS needs a working wrapped chain on D3D12 and a working chain on Vulkan");

  const auto create_xess_chain = [&](bool supported, bool retired) {
    calls.clear();
    return CreateSwapChainWithFallback([&] {
      calls += 'X';
      return supported ? 2 : 0;
    }, [&] {
      calls += 'D';
      return retired;
    }, [&] {
      calls += 'P';
      return 1;
    });
  };
  check(create_xess_chain(true, true) == 2 && calls == "X", "an adopted XeSS proxy is the only chain");
  check(create_xess_chain(false, true) == 1 && calls == "XDP",
        "a refused XeSS proxy retires before plain creation");
  check(create_xess_chain(false, false) == 0 && calls == "XD",
        "an unsafe XeSS retirement does not attempt plain creation");

  const auto dir = argc > 1 ? std::filesystem::path(argv[1])
                            : std::filesystem::path(__FILE__).parent_path();
  const std::ifstream input(dir / "renderer.cpp");
  const std::string source(std::istreambuf_iterator<char>{input.rdbuf()}, {});
  const auto open = FunctionBody(source, "Renderer::OpenFrameList()");
  const auto idle = FunctionBody(source, "void Renderer::OnIdle()");
  const auto present = FunctionBody(source, "void Renderer::ExecutePresent(PresentSource");
  const auto recover = FunctionBody(source, "bool Renderer::RecoverSwapChain()");
  const auto force_loss = FunctionBody(source, "bool Renderer::MaybeForceSwapChainLoss()");
  const auto rebuild = FunctionBody(source, "bool Renderer::RebuildSwapChain()");
  const auto hdr = FunctionBody(source, "bool Renderer::SwitchHdr(");
  const auto apply = FunctionBody(source, "bool Renderer::ApplyFrameGenerationSetting()");
  const auto shutdown = FunctionBody(source, "bool Renderer::Shutdown(");
  const auto switch_fsr = FunctionBody(source, "bool Renderer::SwitchFrameGeneration(");
  const auto switch_dlss = FunctionBody(source, "bool Renderer::SwitchDlssFrameGeneration(");
  check(present.find("XessDisplayAllowed(swap_chain_.present_topology())") != std::string_view::npos &&
            apply.find("ChooseXessChange(") != std::string_view::npos &&
            apply.find("swap_chain_.present_topology()") != std::string_view::npos,
        "XeSS start and active handover check display topology");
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
  check(Before(force_loss, "if (dlssg_.active())", "swap_chain_.ReleaseNativeChain()"),
        "forced loss skips the DLSS frame-generation proxy chain");
  constexpr std::string_view park = "FrameGeneration::PauseScope pause(fg_);";
  const auto requires_park = [&](std::string_view body, std::string_view operation) {
    return Before(body, park, "if (!pause)") && Before(body, "if (!pause)", operation);
  };
  check(requires_park(switch_fsr, "swap_chain_.RecreateOn("), "FSR switch requires a parked pacer");
  check(requires_park(rebuild, "swap_chain_.Rebuild()"), "rebuild requires a parked pacer");
  check(requires_park(recover, "swap_chain_.Recreate("), "recovery requires a parked pacer");
  check(requires_park(force_loss, "swap_chain_.ReleaseNativeChain()"), "forced loss requires a parked pacer");
  check(Before(hdr, "const bool parked = bool(fg_pause);", "BeginParkedSwitch(parked,") &&
            Before(hdr, "BeginParkedSwitch(parked,", "swap_chain_.Recreate(") &&
            Before(hdr, "FrameGeneration::PauseScope fg_pause(fg_);\n  if (!fg_pause) {\n"
                        "    if (RecordParkRefusal(previous, desired)) hdr::SwitchDone(desired, previous);\n"
                        "    return false;\n  }",
                   "swap_chain_.Recreate("),
        "HDR requires a parked pacer on both platforms");

  // Every chain mutation above enters the same mandatory park. Model its
  // wait with a fake clock so two blocked boundaries don't take ten seconds.
  for (const char* boundary : {"switch", "rebuild", "recovery", "forced loss", "HDR"}) {
    bool parked = false;
    bool timed_out = false;
    int changes = 0;
    int waits = 0;
    auto elapsed = std::chrono::seconds::zero();
    const auto advance = [&] {
      if (ffx_fg::WaitForPacerPark(parked, false, timed_out, [&](auto limit) {
            ++waits;
            elapsed += limit;
            return false;
          }, [&] { timed_out = true; })) ++changes;
    };
    advance();
    advance();
    const bool deferred = changes == 0 && waits == 1 && elapsed == std::chrono::seconds(5);
    parked = true;
    advance();
    if (!deferred || changes != 1 || waits != 1) std::printf("Park scenario: %s\n", boundary);
    check(deferred, "two blocked boundaries spend exactly one park wait");
    check(changes == 1 && waits == 1, "a late park permits the chain change without another wait");
  }
  const std::ifstream pacer_input(dir / "frame_generation.cpp");
  const std::string pacer_source(std::istreambuf_iterator<char>{pacer_input.rdbuf()}, {});
  const auto pause_pacer = FunctionBody(pacer_source, "bool FrameGeneration::PausePacer()");
  check(Before(pause_pacer, "pause_ = true;", "ffx_fg::WaitForPacerPark(") &&
            Before(pause_pacer, "ffx_fg::WaitForPacerPark(", "#ifdef _WIN32") &&
            Before(pause_pacer, "PacerTimedOut(\"pause\", /*even_if_hidden=*/true)", "#ifdef _WIN32") &&
            pause_pacer.find("pause_ = false;") == std::string_view::npos,
        "both platforms park with the shared wait policy and keep a timed-out request armed");

  check(Before(apply, "ChooseFrameGenerationTransition(requested, !swap_chain_.empty(),",
               "SwitchFrameGeneration(transition.change)") &&
            Before(apply, "ChooseFrameGenerationTransition(requested, !swap_chain_.empty(),",
                   "SwitchDlssFrameGeneration(transition.change,"),
        "renderer executes the common owner decision for both providers");
  check(Before(apply, "{Provider::kXeSS, xess_active, xess}", "SwitchXessProxy("),
        "XeSS takes and releases the chain through the common owner decision");
  check(Before(shutdown, "retain_if_lost(\"after the first idle wait\")", "swap_chain_.ReleaseNativeChain();") &&
            Before(shutdown, "swap_chain_.ReleaseNativeChain();", "latency::ReleaseXell();"),
        "healthy shutdown releases the XeSS chain before XeLL and lost shutdown retains both");
  const std::ifstream chain_input(dir / "swap_chain.cpp");
  const std::string chain_source(std::istreambuf_iterator<char>{chain_input.rdbuf()}, {});
  const auto chain_init = FunctionBody(chain_source, "bool SwapChain::Initialize(");
  const auto chain_shutdown = FunctionBody(chain_source, "void SwapChain::Shutdown()");
  check(chain_init.find("g_xess_fg_status.Set(XessFgReason::kUnknown)") != std::string_view::npos &&
        chain_shutdown.find("g_xess_fg_status.Set(XessFgReason::kUnknown)") == std::string_view::npos,
        "the XeSS probe resets for a new device, not at shutdown");
  const auto make_chain = FunctionBody(chain_source, "bool SwapChain::MakeChain(PresentOutput output)");
  check(Before(make_chain, "return CreateSwapChainWithFallback(", "XessProxy::Create") &&
            Before(make_chain, "XessProxy::Release(xess_proxy_)", "return Queue()->createSwapChain(desc)"),
        "the native XeSS create hook restores plain presentation after proxy refusal");
  check(Before(make_chain, "const uint32_t buffers = SwapChainBuffers(", "hdr_desc(") &&
            make_chain.find("SharesNativeQueue(") != std::string_view::npos &&
            make_chain.find("kFramesInFlight + ") == std::string_view::npos,
        "every chain asks for the buffers the rule gives, one more on a shared queue");
  const auto unusable = FunctionBody(chain_source, "bool ChainIsUnusable(");
  check(unusable.find("SwapChainUnusable(") != std::string_view::npos &&
            unusable.find(".surface == VK_NULL_HANDLE") != std::string_view::npos &&
            unusable.find("pickedSurfaceFormat.format == VK_FORMAT_UNDEFINED") != std::string_view::npos,
        "the chain check reads the Vulkan chain's own surface and picked format through the rule");
  check(Before(make_chain, "if (!swap_chain_) {\n    REXLOG_ERROR(\"[gpu] Plume could not create the swap chain\");",
               "ChainIsUnusable(*swap_chain_)") &&
            Before(make_chain, "ChainIsUnusable(*swap_chain_)", "device_->Refuse(") &&
            Before(make_chain, "device_->Refuse(", "InitializeBackBuffers(latency)"),
        "an unusable chain is refused, with its reason for the box, before any back buffer is made");
  const auto release_chain = FunctionBody(chain_source, "bool SwapChain::ReleaseNativeChain()");
  check(Before(release_chain, "framebuffers_.clear();", "swap_chain_.reset();") &&
            Before(release_chain, "swap_chain_.reset();", "XessProxy::Release(xess_proxy_);"),
        "the back buffers and Plume proxy reference are gone before SDK destruction");
  const auto recreate_on = FunctionBody(chain_source, "SwapChain::Recreated SwapChain::RecreateOn(");
  const auto rebind = FunctionBody(chain_source, "void SwapChain::RecreateXessProxy(");
  check(Before(recreate_on, "const bool released = ReleaseNativeChain();", "if (released && between)") &&
            Before(recreate_on, "if (released && between)", "between();") &&
            Before(rebind, "RecreateOn(", "auto next = replace_xell();") &&
            Before(rebind, "auto next = replace_xell();", "XessProxy::Prepare(*device_, std::move(next))"),
        "XeLL replacement runs between proxy retirement and rebinding");
  const auto retired = recreate_on.find("const bool released = ReleaseNativeChain();");
  const auto rebuild_plain = recreate_on.find("if (!MakeChain(output)");
  check(retired < rebuild_plain && rebuild_plain < recreate_on.find("return Recreated::kLost;", retired),
        "a healthy device can rebuild its plain chain after failed XeSS teardown");
  const auto install = FunctionBody(chain_source, "bool SwapChain::InstallXessProxy(");
  check(Before(install, "latency::XellForProxy(", "XessProxy::Prepare(") &&
            install.find("CreateXellReducer(") == std::string_view::npos,
        "initial proxy creation uses the module's XeLL owner");
  const auto wrapper_start = switch_dlss.find("if (on && !FrameGenerationChainReady(");
  const auto wrapper_check = wrapper_start == std::string_view::npos ? std::string_view{}
                                                                    : switch_dlss.substr(wrapper_start);
  check(Before(wrapper_check, "ActiveBackend() == Backend::kD3D12,", "swap_chain_.SetFactoryWrapper(nullptr)"),
        "the DLSS switch requires a DXGI wrapper on D3D12");
  check(Before(wrapper_check, "swap_chain_.through_wrapper()))", "swap_chain_.SetFactoryWrapper(nullptr)"),
        "the DLSS switch checks whether its new chain was actually wrapped");
  check(Before(switch_dlss, "if (on && !FrameGenerationChainReady(", "swap_chain_.SetFactoryWrapper(nullptr)") &&
        Before(switch_dlss, "swap_chain_.SetFactoryWrapper(nullptr)", "dlssg_.CompleteSwitch("),
        "a refused DLSS wrapper tries the plain chain before publishing the result");

  std::printf("swap chain rules: %d checks, %d failed\n", checks, failed);
  return failed != 0;
}
