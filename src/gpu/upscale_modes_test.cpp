// Check of the upscalers' saved words, startup and live state, mode tables and ratios.
// It runs without a device or a vendor runtime.
//
//   cmake --build <build dir> --target larecomp_upscale_modes_test     (src/gpu/CMakeLists.txt)
//   <build dir>/src/gpu/larecomp_upscale_modes_test
//
// The expected values are the vendors' own (AMD's ratios 1, 1.5, 1.7, 2, 3; NVIDIA's DLSS sizes: quality 66.7%, balanced 58%, performance
// 50%, ultra performance 33.3%), written out here again on purpose, so a change in the header alone fails here. The scene's size is
// computed by upscale_sizes.h on the grid of twentieths with a floor of 0.5x; the
// rows below are what a live change of the mode moves the scene's images to at 720p, 1080p, 1440p and 4K.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "render_scale.h"
#include "settings/generated/settings_gpu.h"
#include "temporal_backend.h"
#include "upscale_modes.h"
#include "xess_sr_policy.h"
#include "upscale_sizes.h"
#include "mc_engine/hooks/frame_limit.h"

using namespace mcla::gpu;
namespace um = mcla::gpu::upscale_modes;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what.c_str());
  }
}

void CheckN(uint64_t got, uint64_t want, const std::string& what) {
  ++g_checks;
  if (got != want) {
    ++g_failed;
    std::printf("FAILED: %s: got %llu, want %llu\n", what.c_str(), (unsigned long long)got, (unsigned long long)want);
  }
}

const UpscaleMode kModesInOrder[] = {UpscaleMode::kNativeAa, UpscaleMode::kQuality, UpscaleMode::kBalanced, UpscaleMode::kPerformance,
                                     UpscaleMode::kUltraPerformance};
const UpscaleMode kAllModes[] = {UpscaleMode::kNativeAa, UpscaleMode::kQuality, UpscaleMode::kBalanced,
                                 UpscaleMode::kPerformance, UpscaleMode::kUltraPerformance,
                                 UpscaleMode::kUltraQualityPlus, UpscaleMode::kUltraQuality};
const Upscaler kChoices[] = {Upscaler::kOff, Upscaler::kFsr31, Upscaler::kFsr4, Upscaler::kDlss, Upscaler::kXeSS,
#if defined(__APPLE__)
                             Upscaler::kMetalFx,
#endif
};

void TheTables() {
  const char* words[] = {"native_aa", "quality", "balanced", "performance", "ultra_performance"};
  const char* dlss_words[] = {"dlaa", "quality", "balanced", "performance", "ultra_performance"};
  const char* names[] = {"NATIVE AA", "QUALITY", "BALANCED", "PERFORMANCE", "ULTRA PERFORMANCE"};
  const char* dlss_names[] = {"DLAA", "QUALITY", "BALANCED", "PERFORMANCE", "ULTRA PERFORMANCE"};
  const uint32_t percent[] = {100, 67, 59, 50, 33};
  const uint32_t dlss_percent[] = {100, 67, 58, 50, 33};
  const double ratio[] = {1.0, 1.5, 1.7, 2.0, 3.0};
  const double dlss_ratio[] = {1.0, 1.5, 1.0 / 0.58, 2.0, 3.0};
  for (size_t i = 0; i < 5; ++i) {
    const UpscaleMode m = kModesInOrder[i];
    const ModeInfo& f = um::InfoOf(Upscaler::kFsr31, m);
    const ModeInfo& f4 = um::InfoOf(Upscaler::kFsr4, m);
    const ModeInfo& off = um::InfoOf(Upscaler::kOff, m);
    const ModeInfo& d = um::InfoOf(Upscaler::kDlss, m);
    const std::string at = std::string(" for ") + words[i];
    Check(std::string(f.cvar) == words[i] && std::string(f.name) == names[i], "FSR 3.1 word and name" + at);
    CheckN(f.percent, percent[i], "FSR 3.1 percent" + at);
    Check(f.ratio == ratio[i], "FSR 3.1 ratio" + at);
    Check(&f4 == &f && &off == &f, "FSR 4 and `off` take FSR's table" + at);
    Check(std::string(d.cvar) == dlss_words[i] && std::string(d.name) == dlss_names[i], "DLSS word and name" + at);
    CheckN(d.percent, dlss_percent[i], "DLSS percent" + at);
    Check(std::abs(d.ratio - dlss_ratio[i]) < 1e-12, "DLSS ratio" + at);
    // The percent shown in the menu is the render size's share of the output, from the ratio.
    CheckN(uint64_t(std::lround(100.0 / f.ratio)), f.percent, "FSR 3.1 percent is 100 / ratio" + at);
    CheckN(uint64_t(std::lround(100.0 / d.ratio)), d.percent, "DLSS percent is 100 / ratio" + at);
  }
  Check(&um::InfoOf(Upscaler::kFsr31, UpscaleMode::kCount) == &um::InfoOf(Upscaler::kFsr31, UpscaleMode::kNativeAa),
        "a mode out of range reads the first row, not memory beyond the table");
  Check(&um::InfoOf(Upscaler::kDlss, UpscaleMode(200)) == &um::InfoOf(Upscaler::kDlss, UpscaleMode::kNativeAa),
        "... in DLSS's table too");
}

void TheXeSSTable() {
  const UpscaleMode modes[] = {UpscaleMode::kNativeAa, UpscaleMode::kUltraQualityPlus, UpscaleMode::kUltraQuality,
                               UpscaleMode::kQuality, UpscaleMode::kBalanced, UpscaleMode::kPerformance,
                               UpscaleMode::kUltraPerformance};
  const char* words[] = {"native_aa", "ultra_quality_plus", "ultra_quality", "quality", "balanced",
                         "performance", "ultra_performance"};
  const char* names[] = {"NATIVE AA", "ULTRA QUALITY PLUS", "ULTRA QUALITY", "QUALITY", "BALANCED",
                         "PERFORMANCE", "ULTRA PERFORMANCE"};
  const double ratios[] = {1.0, 1.3, 1.5, 1.7, 2.0, 2.3, 3.0};
  CheckN(std::size(um::kXeSSModes), std::size(modes), "XeSS has seven modes");
  for (size_t i = 0; i < std::size(modes); ++i) {
    const ModeInfo& info = ModeInfoOf(Upscaler::kXeSS, modes[i]);
    const std::string at = std::string(" for XeSS ") + words[i];
    Check(um::kXeSSModes[i].mode == modes[i], "quality order" + at);
    Check(std::string(info.cvar) == words[i] && std::string(info.name) == names[i], "word and name" + at);
    Check(info.ratio == ratios[i] && info.percent == std::lround(100.0 / ratios[i]), "nominal render size" + at);
  }
}

void TheUpscalerWords() {
  Upscaler u = Upscaler::kDlss;
  Check(um::ParseUpscaler("off", &u) && u == Upscaler::kOff, "off");
  u = Upscaler::kDlss;
  Check(um::ParseUpscaler("", &u) && u == Upscaler::kOff, "the empty word is off");
  Check(um::ParseUpscaler("OFF", &u) && u == Upscaler::kOff, "OFF");
  Check(um::ParseUpscaler("fsr31", &u) && u == Upscaler::kFsr31, "fsr31");
  Check(um::ParseUpscaler("FSR3.1", &u) && u == Upscaler::kFsr31, "FSR3.1");
  Check(um::ParseUpscaler("fsr 3.1", &u) && u == Upscaler::kFsr31, "fsr 3.1");
  Check(um::ParseUpscaler("fsr4", &u) && u == Upscaler::kFsr4, "fsr4");
  Check(um::ParseUpscaler("Fsr 4", &u) && u == Upscaler::kFsr4, "Fsr 4");
  Check(um::ParseUpscaler("dlss", &u) && u == Upscaler::kDlss, "dlss");
  Check(um::ParseUpscaler("DLSS", &u) && u == Upscaler::kDlss, "DLSS");
  Check(um::ParseUpscaler("XeSS", &u) && u == Upscaler::kXeSS, "XeSS");
  const char* bad[] = {"fsr", "fsr3", "fsr 5", "xess3", "on", "dlss4", "auto"};
  for (const char* w : bad) {
    u = Upscaler::kDlss;
    Check(!um::ParseUpscaler(w, &u) && u == Upscaler::kOff, std::string("'") + w + "' is refused and reads as off");
  }
  // The word a choice is saved as, and back.
  const char* shown[] = {"OFF", "FSR 3.1", "FSR 4", "DLSS", "XeSS", "MetalFX"};
  const char* saved[] = {"off", "fsr31", "fsr4", "dlss", "xess", "metalfx"};
  const std::optional<size_t> fsr_slots[] = {std::nullopt, 0, 1, std::nullopt, std::nullopt, std::nullopt};
  for (size_t i = 0; i < std::size(kChoices); ++i) {
    Upscaler back = Upscaler::kFsr4;
    CheckN(uint32_t(kChoices[i]), i, std::string("the stored ordinal of ") + shown[i]);
    Check(std::string(UpscalerCvarValue(kChoices[i])) == saved[i] &&
              ParseUpscaler(saved[i], &back) && back == kChoices[i],
          std::string("the saved word of ") + shown[i] + " parses back");
    Check(std::string(UpscalerName(kChoices[i])) == shown[i], std::string("the name of ") + shown[i]);
    Check(um::HasStartupPath(kChoices[i]) == ((i > 0 && i < 4) || i == 5),
          std::string("startup sizing policy for ") + shown[i]);
    Check(um::FsrIndex(kChoices[i]) == fsr_slots[i], std::string("FidelityFX provider slot for ") + shown[i]);
  }
}

void TheModeWords() {
  UpscaleMode m = UpscaleMode::kPerformance;
  Check(um::ParseMode("native_aa", &m) && m == UpscaleMode::kNativeAa, "native_aa");
  m = UpscaleMode::kPerformance;
  Check(um::ParseMode("dlaa", &m) && m == UpscaleMode::kNativeAa, "dlaa is DLSS's word for the first mode");
  Check(um::ParseMode("DLAA", &m) && m == UpscaleMode::kNativeAa, "DLAA");
  Check(um::ParseMode("Quality", &m) && m == UpscaleMode::kQuality, "Quality");
  Check(um::ParseMode("balanced", &m) && m == UpscaleMode::kBalanced, "balanced");
  Check(um::ParseMode("PERFORMANCE", &m) && m == UpscaleMode::kPerformance, "PERFORMANCE");
  Check(um::ParseMode("ultra_performance", &m) && m == UpscaleMode::kUltraPerformance, "ultra_performance");
  const char* bad[] = {"", "ultra performance", "ultra-performance", "ultra", "native", "auto", "max"};
  for (const char* w : bad) {
    m = UpscaleMode::kPerformance;
    Check(!um::ParseMode(w, &m) && m == UpscaleMode::kNativeAa, std::string("'") + w + "' is refused and reads as Native AA");
  }
  // Every row of FSR's table parses to its own mode: the setting's words are the table's.
  for (size_t i = 0; i < 5; ++i) {
    UpscaleMode back = UpscaleMode::kCount;
    Check(um::ParseMode(um::kFsrModes[i].cvar, &back) && back == kModesInOrder[i], std::string("the word '") + um::kFsrModes[i].cvar + "' parses to its row");
  }
}

void WhichModesRun() {
  CheckN(std::size(kChoices), uint32_t(Upscaler::kCount), "all provider ordinals are covered");
  CheckN(std::size(kAllModes), uint32_t(UpscaleMode::kCount), "all mode ordinals are covered");
  CheckN(kDlssModeCount, std::size(kModesInOrder), "DLSS backend scans exactly five modes");
  for (uint32_t index = 0; index < kDlssModeCount; ++index) {
    const auto mode = UpscaleMode(index);
    Check(index < std::size(kModesInOrder) && mode == kModesInOrder[index] &&
              ModeRuns(Upscaler::kDlss, mode),
          "DLSS backend scans only its own modes in order");
  }
  const size_t expected_counts[] = {0, 5, 5, 5, 7, 5};
  for (size_t i = 0; i < std::size(kChoices); ++i) {
    for (size_t mode = 0; mode < std::size(kAllModes); ++mode) {
      Check(ModeRuns(kChoices[i], kAllModes[mode]) == (mode < expected_counts[i]),
            std::string(UpscalerName(kChoices[i])) + " mode availability");
    }
  }
  Check(!um::Runs(Upscaler::kFsr31, UpscaleMode::kCount), "a mode out of range does not run");
  Check(!um::Runs(Upscaler::kXeSS, UpscaleMode::kCount), "XeSS rejects an out-of-range mode");
  UpscalerAvailability availability;
  availability.dlss_modes_refused = 0xffffffffu;
  Check(availability.DlssModeRefused(UpscaleMode::kUltraPerformance) &&
            !availability.DlssModeRefused(UpscaleMode::kUltraQuality) &&
            !availability.DlssModeRefused(UpscaleMode::kUltraQualityPlus),
        "DLSS refusals report only DLSS modes");
}

void SavedSettingsAndStartup() {
  using namespace larecomp::settings;
  const auto save = [](auto& setting, const char* word) {
    // The same text parser used when a saved choice is loaded at the file layer.
    Check(setting.SetText(rex::SettingLayer::kFile, word).has_value(), std::string("load saved ") + word);
  };
  for (Upscaler choice : kChoices) {
    save(mcla_gpu_upscaler, UpscalerCvarValue(choice));
    Check(ReadUpscalerSettings().upscaler == choice, "saved provider reaches renderer settings");
    for (UpscaleMode mode : kAllModes) {
      if (!ModeRuns(choice, mode)) {
        continue;
      }
      const char* word = ModeInfoOf(choice, mode).cvar;
      switch (choice) {
        case Upscaler::kFsr31: save(mcla_gpu_fsr31_mode, word); break;
        case Upscaler::kFsr4: save(mcla_gpu_fsr4_mode, word); break;
        case Upscaler::kDlss: save(mcla_gpu_dlss_mode, word); break;
        case Upscaler::kXeSS: save(mcla_gpu_xess_mode, word); break;
#if defined(__APPLE__)
        case Upscaler::kMetalFx: save(mcla_gpu_metalfx_mode, word); break;
#endif
        default: break;
      }
      Check(ReadUpscalerSettings().mode == mode, "saved provider mode reaches renderer settings");
    }
  }
  save(mcla_gpu_xess_mode, "ultra_quality_plus");
  save(mcla_gpu_upscaler, "xess");
  Check(!PeekStartUpscale().decided, "startup has yet to publish its choice");
  // Even a PC with all the existing providers available cannot run XeSS.
  PublishUpscalerAvailability(true, true, true);
  PublishDlssAvailability(true, true, false, false);
#if defined(__APPLE__)
  PublishMetalFxAvailability(true, true);
#endif
  const StartUpscale start = GetStartUpscale();
  Check(start.decided && !start.probed && !start.runs && start.ratio == 1.0 &&
            start.upscaler == Upscaler::kXeSS && start.mode == UpscaleMode::kUltraQualityPlus,
        "unavailable XeSS starts at full size and retains the chosen provider and mode");
  Check(!GetUpscalerAvailability().CanRun(Upscaler::kXeSS) &&
            GetUpscalerAvailability().running == Upscaler::kOff &&
            mcla_gpu_upscaler.Get() == "xess" && mcla_gpu_xess_mode.Get() == "ultra_quality_plus",
        "XeSS is off with both saved settings intact");

  save(mcla_gpu_dlss_mode, "ultra_quality_plus");
  Check(SavedUpscaleMode(Upscaler::kDlss) == UpscaleMode::kNativeAa,
        "a XeSS-only word in the DLSS setting falls back to DLAA");

  using Source = RenderScaleChoice::Source;
  // At 1920x1080 the display is 1.5x, the manual setting is 2x, and FSR 1 Quality is 1x.
  save(mcla_gpu_resolution_scale, "2");
  save(mcla_gpu_fsr_preset, "quality");
  for (bool fsr1 : {false, true}) {
    save(mcla_gpu_fsr, fsr1 ? "true" : "false");
    for (Upscaler choice : kChoices) {
      save(mcla_gpu_upscaler, UpscalerCvarValue(choice));
      const RenderScaleChoice sizing = ChooseStartRenderScale(1920, 1080);
      const std::string setting = std::string(UpscalerName(choice)) +
                                  (fsr1 ? " with FSR 1 Quality" : " with manual scale");
      if (choice == Upscaler::kOff || choice == Upscaler::kXeSS) {
        Check(sizing.source == (fsr1 ? Source::kPreset : Source::kAsked) &&
                  sizing.scale == (fsr1 ? Scale{20} : Scale{40}),
              setting + " uses the player's scale from startup");
      } else {
        Check(sizing.source == Source::kUpscaler && sizing.scale == Scale{30},
              setting + " keeps the existing temporal upscaler startup scale");
      }
    }
  }
  save(mcla_gpu_upscaler, "dlss");
  const auto capped = ChooseStartRenderScale(5120, 2880, [](Scale) { return Scale{60}; });
  Check(capped.scale == Scale{60} && capped.limited && GetRenderScaleStatus().running == Scale{60},
        "startup publishes the admitted output scale");
}

void PublishedWordsAndKeys() {
  std::vector<um::ChoiceKey> choice_keys;
  std::vector<um::RetryKey> retry_keys;
  for (Upscaler choice : kChoices) {
    for (size_t i = 0; i < std::size(kAllModes); ++i) {
      const UpscaleMode mode = kAllModes[i];
      CheckN(uint32_t(mode), i, "mode ordinal");
      for (uint32_t flags = 0; flags < 8; ++flags) {
        const StartUpscale start{bool(flags & 1u), bool(flags & 2u), choice, bool(flags & 4u), mode};
        const auto back = um::UnpackStartUpscale(um::PackStartUpscale(start));
        Check(back.decided == start.decided && back.probed == start.probed && back.runs == start.runs &&
                  back.upscaler == choice && back.mode == mode &&
                  back.ratio == (start.runs ? ModeInfoOf(choice, mode).ratio : 1.0),
              "startup word round trips each provider, mode and flag");
      }
      const um::RetryKey retry{choice, mode, 20};
      Check(std::find(retry_keys.begin(), retry_keys.end(), retry) == retry_keys.end() &&
                retry.upscaler == choice && retry.mode == mode &&
                retry != um::RetryKey{choice, mode, 21},
            "retry key distinguishes provider, mode and output scale");
      retry_keys.push_back(retry);
    }
    PublishRunningUpscaler(choice);
    for (Upscaler effective : kChoices) {
      PublishKeptUpscaler(effective);
      PublishUpscalerSwitching(true);
      const auto availability = GetUpscalerAvailability();
      Check(availability.running == choice && availability.kept == effective && availability.switching,
            "running and kept retain every provider independently during a switch");
      for (uint32_t flags = 0; flags < 4; ++flags) {
        const um::ChoiceKey key{choice, effective, bool(flags & 1u), bool(flags & 2u)};
        Check(std::find(choice_keys.begin(), choice_keys.end(), key) == choice_keys.end() &&
                  key.chosen == choice && key.effective == effective,
              "choice key distinguishes both providers and both flags");
        choice_keys.push_back(key);
      }
    }
  }
  PublishRunningUpscaler(Upscaler::kOff);
  PublishKeptUpscaler(Upscaler::kOff);
  PublishUpscalerSwitching(false);
}

void TheSceneSizeOfEachMode() {
  constexpr UpscaleExtent guest{1280, 720};
  struct Output {
    const char* name;
    uint32_t n;
    uint32_t fsr[5];
    uint32_t dlss[5];
  };
  const Output outputs[] = {
      {"1080p (1.5x)", 30, {30, 20, 18, 15, 10}, {30, 20, 17, 15, 10}},
      {"1440p (2x)", 40, {40, 27, 24, 20, 13}, {40, 27, 23, 20, 13}},
      {"4K (3x)", 60, {60, 40, 35, 30, 20}, {60, 40, 35, 30, 20}},
      {"4608x2592", 72, {72, 48, 42, 36, 24}, {72, 48, 42, 36, 24}},
      {"5120x2880", 80, {80, 53, 47, 40, 27}, {80, 53, 46, 40, 27}},
      {"6016x3384", 94, {94, 63, 55, 47, 31}, {94, 63, 55, 47, 31}},
      {"8K (6x)", 120, {120, 80, 71, 60, 40}, {120, 80, 70, 60, 40}},
      {"720p (1x)", 20, {20, 13, 12, 10, 10}, {20, 13, 12, 10, 10}},  // ultra performance 6.67 is below the floor: brought up to 10
  };
  for (const Output& o : outputs) {
    for (size_t i = 0; i < 5; ++i) {
      const auto f = SolveUpscaleSize(Scale{o.n}, guest, Upscaler::kFsr31, kModesInOrder[i]).scene;
      const auto d = SolveUpscaleSize(Scale{o.n}, guest, Upscaler::kDlss, kModesInOrder[i]).scene;
      CheckN(f.scale.n, o.fsr[i], std::string("FSR scene scale at ") + o.name + ", mode " + um::kFsrModes[i].cvar);
      CheckN(d.scale.n, o.dlss[i], std::string("DLSS scene scale at ") + o.name + ", mode " + um::kDlssModes[i].cvar);
    }
  }
  // Native AA draws the scene at the output's own size; every other mode draws it smaller.
  for (const Output& o : outputs) {
    Check(SolveUpscaleSize(Scale{o.n}, guest, Upscaler::kFsr31, UpscaleMode::kNativeAa).scene.scale.n ==
              o.n, std::string("native AA is the output's scale at ") + o.name);
  }
  // A live change from one mode to another is a move of the scene's images from one of these scales to the other (SwitchPath): the
  // scales are different for different modes, so the move is never a no-op, and going back lands on the same scale as the first time.
  const Scale quality =
      SolveUpscaleSize(Scale{30}, guest, Upscaler::kFsr31, UpscaleMode::kQuality).scene.scale;
  const Scale perf =
      SolveUpscaleSize(Scale{30}, guest, Upscaler::kFsr31, UpscaleMode::kPerformance).scene.scale;
  Check(quality != perf, "quality and performance are different scales at 1080p");
  Check(SolveUpscaleSize(Scale{30}, guest, Upscaler::kFsr31, UpscaleMode::kQuality).scene.scale == quality,
        "back to quality: the same scale");
  // The same mode on another output is another scale: the window or the render scale moving makes the scene move too.
  Check(SolveUpscaleSize(Scale{40}, guest, Upscaler::kFsr31, UpscaleMode::kQuality).scene.scale != quality,
        "quality at 1440p is another scale than at 1080p");
}

void SceneSizeParity() {
  constexpr UpscaleExtent guest{1280, 720};
  for (const Upscaler upscaler : {Upscaler::kFsr31, Upscaler::kFsr4, Upscaler::kDlss}) {
    for (const UpscaleMode mode : kModesInOrder) {
      for (uint32_t n = 10; n <= 60; ++n) {
        // The previous ChooseSceneScale rounded before applying the floor.
        const auto step = uint32_t(std::round(n / um::InfoOf(upscaler, mode).ratio));
        const uint32_t legacy = std::max(step, 10u);
        const auto live = SolveUpscaleSize(Scale{n}, guest, upscaler, mode);
        const auto start = SolveStartUpscaleSize(Scale{n}, guest, {true, true, upscaler, true, mode});
        const std::string label =
            std::string(um::CvarValue(upscaler)) + " " + um::InfoOf(upscaler, mode).cvar +
            " at output step " + std::to_string(n);
        Check(live.scene.scale.n == legacy && live.scene.limited == (step < 10) &&
                  live.render == UpscaleExtent{legacy * 64, legacy * 36} &&
                  live.verdict == UpscaleSizeVerdict::kReady, label + " matches legacy sizing");
        Check(start.scene.scale == live.scene.scale && start.scene.limited == live.scene.limited &&
                  start.render == live.render, label + " matches at startup");
      }
    }
  }
}

void XeSSSceneSizes() {
  constexpr UpscaleExtent guest{1280, 720};
  constexpr UpscaleExtent windows[] = {{1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160},
                                        {2560, 1600}};
  for (const auto window : windows) {
    const Scale output = ChooseUpscalerOutputScale(0, false, FsrPreset::kCustom,
                                                   window.width, window.height).scale;
    if (window.height == 1600) Check(output == Scale{40}, "fit the 16:9 area of a taller window");
    for (const auto& entry : um::kXeSSModes) {
      const uint32_t n = std::max(10u, uint32_t(std::round(output.n / entry.info.ratio)));
      const UpscaleExtent exact{n * 64, n * 36};
      const XeSSInputLimits limits{exact, exact, exact};
      const StartUpscale choice{true, true, Upscaler::kXeSS, true, entry.mode};
      const auto live = SolveUpscaleSize(output, guest, Upscaler::kXeSS, entry.mode, limits);
      const auto start = SolveStartUpscaleSize(output, guest, choice, limits);
      const std::string label = std::string(entry.info.cvar) + " at " +
                               std::to_string(window.width) + "x" + std::to_string(window.height);
      Check(live.verdict == UpscaleSizeVerdict::kReady && live.scene.scale.n == n &&
                live.render == exact, label + " uses the SDK optimum");
      Check(start.verdict == live.verdict && start.scene.scale == live.scene.scale &&
                start.render == live.render, label + " gets the same startup pair");
      if (entry.mode != UpscaleMode::kNativeAa) {
        const UpscaleExtent next{exact.width + 64, exact.height + 36};
        const UpscaleExtent between{exact.width + 32, exact.height + 18};
        const auto rounded = SolveUpscaleSize(output, guest, Upscaler::kXeSS, entry.mode,
                                              XeSSInputLimits{between, exact, next});
        Check(rounded.verdict == UpscaleSizeVerdict::kReady && rounded.render == next,
              label + " chooses the larger step on a width tie");
        const auto refused = SolveUpscaleSize(output, guest, Upscaler::kXeSS, entry.mode,
                                              XeSSInputLimits{between, between, between});
        Check(refused.verdict == UpscaleSizeVerdict::kRefused && refused.scene.scale == output,
              label + " refuses an unreachable pair");
      }
    }
  }

  const auto solve = [&](UpscaleMode mode, std::optional<XeSSInputLimits> limits) {
    return SolveUpscaleSize(Scale{40}, guest, Upscaler::kXeSS, mode, limits);
  };
  constexpr auto quality = UpscaleMode::kQuality;
  const auto missing = solve(quality, std::nullopt);
  Check(missing.verdict == UpscaleSizeVerdict::kNotReady && missing.render == UpscaleExtent{2560, 1440},
        "missing limits keep the output pair");
  const auto off = SolveStartUpscaleSize(Scale{40}, guest, {true, true, Upscaler::kXeSS, false, quality});
  Check(off.verdict == UpscaleSizeVerdict::kReady && off.scene.scale == Scale{40},
        "a saved but unavailable choice sizes the plain startup");
  const XeSSInputLimits smaller{{1280, 720}, {640, 360}, {2560, 1440}};
  Check(solve(UpscaleMode::kNativeAa, smaller).render == UpscaleExtent{2560, 1440},
        "Native AA stays 1:1 even if the optimum is smaller");
  Check(solve(UpscaleMode::kNativeAa, XeSSInputLimits{{1280, 720}, {640, 360}, {1280, 720}})
                .verdict == UpscaleSizeVerdict::kRefused, "Native AA refuses a range excluding 1:1");
  Check(solve(quality, XeSSInputLimits{{1280, 737}, {1200, 730}, {1360, 756}})
                .render == UpscaleExtent{1344, 756}, "the closest width must also fit the height");
  for (const auto size : {UpscaleExtent{576, 324}, {3904, 2196}, {0, 0}}) {
    Check(solve(quality, XeSSInputLimits{size, size, size}).verdict == UpscaleSizeVerdict::kRefused,
          "refuse a pair below the floor, above the cap or with no extent");
  }
  // The ordinary scene ceiling remains 3x even when the output ceiling grows.
  // A genuinely larger output may still need a larger XeSS input.
  const UpscaleExtent over_player_cap{3904, 2196};
  const XeSSInputLimits over_limits{over_player_cap, over_player_cap, over_player_cap};
  Check(SolveUpscaleSize(Scale{60}, guest, Upscaler::kXeSS, quality, over_limits).verdict ==
            UpscaleSizeVerdict::kRefused,
        "XeSS at 4K retains the player scene ceiling");
  const UpscaleExtent eight_k{7680, 4320};
  const XeSSInputLimits eight_k_limits{eight_k, eight_k, eight_k};
  const auto large = SolveUpscaleSize(Scale{120}, guest, Upscaler::kXeSS,
                                      UpscaleMode::kNativeAa, eight_k_limits);
  Check(large.verdict == UpscaleSizeVerdict::kReady && large.render == eight_k,
        "XeSS can select an 8K native-AA pair when the device accepts it");
  Check(solve(quality, XeSSInputLimits{{1280, 720}, {1344, 720}, {1280, 756}})
                .verdict == UpscaleSizeVerdict::kRefused, "refuse reversed SDK bounds");
}

void XeSSCapturedSizes() {
  constexpr UpscaleExtent guest{1280, 720};
  using enum UpscaleMode;
  constexpr UpscaleMode modes[] = {kNativeAa, kUltraQualityPlus, kUltraQuality, kQuality,
                                   kBalanced, kPerformance, kUltraPerformance};
  constexpr Scale outputs[] = {Scale{20}, Scale{30}, Scale{40}};
  struct SizeCase {
    UpscaleExtent optimum;
    UpscaleExtent pick;  // Empty when the mode is refused.
  };
  // XeSS 3.0.2 reports the optimum as the minimum and the output as the maximum.
  constexpr SizeCase sizes[][std::size(modes)] = {
      {{{1280, 720}, {1280, 720}}, {{985, 554}, {1024, 576}}, {{854, 480}, {896, 504}},
       {{753, 424}, {768, 432}}, {{640, 360}, {640, 360}}, {{557, 314}, {}}, {{427, 240}, {}}},
      {{{1920, 1080}, {1920, 1080}}, {{1477, 831}, {1536, 864}}, {{1280, 720}, {1280, 720}},
       {{1130, 636}, {1152, 648}}, {{960, 540}, {960, 540}}, {{835, 470}, {896, 504}},
       {{640, 360}, {640, 360}}},
      {{{2560, 1440}, {2560, 1440}}, {{1970, 1108}, {1984, 1116}}, {{1707, 960}, {1728, 972}},
       {{1506, 848}, {1536, 864}}, {{1280, 720}, {1280, 720}}, {{1114, 627}, {1152, 648}},
       {{854, 480}, {896, 504}}},
  };
  static_assert(std::size(sizes) == std::size(outputs));
  for (size_t i = 0; i < std::size(outputs); ++i) {
    const UpscaleExtent output = UpscaleSizeAt(outputs[i], guest);
    for (size_t m = 0; m < std::size(modes); ++m) {
      const auto& [optimum, pick] = sizes[i][m];
      const XeSSInputLimits limits{optimum, optimum, output};
      const auto result = SolveUpscaleSize(outputs[i], guest, Upscaler::kXeSS, modes[m], limits);
      const bool fits = pick.width != 0;
      Check(result.verdict == (fits ? UpscaleSizeVerdict::kReady : UpscaleSizeVerdict::kRefused) &&
                result.render == (fits ? pick : output),
            "XeSS 3.0.2 " + std::to_string(output.height) + "p " + um::InfoOf(Upscaler::kXeSS, modes[m]).cvar);
    }
  }
}

void XeSSOptimumBounds() {
  constexpr UpscaleExtent hd{1280, 720};
  constexpr UpscaleExtent uhd{3840, 2160};
  constexpr UpscaleExtent half{640, 360};
  using enum UpscaleMode;
  struct RefusedCase {
    const char* name;
    Scale output;
    UpscaleExtent guest;
    UpscaleMode mode;
    XeSSInputLimits limits;
  };
  constexpr RefusedCase cases[] = {
      {"optimum just below floor", {30}, hd, kQuality, {{639, 359}, {639, 359}, {1920, 1080}}},
      {"optimum width below floor at a different guest size", {20}, {1600, 900}, kQuality,
       {{799, 451}, {799, 451}, {1600, 900}}},
      {"optimum height below floor", {20}, hd, kQuality, {{641, 359}, {641, 359}, hd}},
      {"optimum width above cap despite an overlapping range", {60}, hd, kUltraQualityPlus,
       {{3841, 2160}, half, {3841, 2160}}},
      {"optimum height above cap despite an overlapping range", {60}, hd, kUltraQualityPlus,
       {{3840, 2161}, half, {3840, 2161}}},
      {"Native AA optimum below floor with 1:1 in range", {20}, hd, kNativeAa, {{639, 359}, {639, 359}, hd}},
      {"optimum above a larger output", {61}, hd, kUltraQualityPlus,
       {{3969, 2233}, {3969, 2233}, {3969, 2233}}},
      {"unreasonably large scale", {65536}, hd, kNativeAa, {{1280, 720}, {1280, 720}, {1280, 720}}},
  };
  for (const auto& c : cases) {
    const StartUpscale choice{true, true, Upscaler::kXeSS, true, c.mode};
    const auto live = SolveUpscaleSize(c.output, c.guest, Upscaler::kXeSS, c.mode, c.limits);
    const auto start = SolveStartUpscaleSize(c.output, c.guest, choice, c.limits);
    const auto plain = UpscaleSizeAt(c.output, c.guest);
    Check(live.verdict == UpscaleSizeVerdict::kRefused && live.scene.scale == c.output &&
              live.render == plain, std::string(c.name) + " refuses the live mode at the plain size");
    Check(start.verdict == UpscaleSizeVerdict::kRefused && start.scene.scale == c.output &&
              start.render == plain, std::string(c.name) + " refuses the startup mode at the plain size");
  }
  const auto at_cap = SolveUpscaleSize(Scale{60}, hd, Upscaler::kXeSS, kNativeAa,
                                       XeSSInputLimits{uhd, uhd, uhd});
  Check(at_cap.verdict == UpscaleSizeVerdict::kReady && at_cap.render == uhd,
        "Native AA accepts the exact scene cap");
  const auto above_output = SolveUpscaleSize(Scale{40}, hd, Upscaler::kXeSS, kUltraQualityPlus,
                                             XeSSInputLimits{uhd, uhd, uhd});
  Check(above_output.verdict == UpscaleSizeVerdict::kReady && above_output.render == uhd,
        "the upper scene bound is the grid cap even for a smaller output");
  for (const uint32_t n : {72u, 80u, 94u}) {
    const Scale output{n};
    const auto native = UpscaleSizeAt(output, hd);
    const XeSSInputLimits limits{native, native, native};
    const StartUpscale choice{true, true, Upscaler::kXeSS, true, kNativeAa};
    const auto live = SolveUpscaleSize(output, hd, Upscaler::kXeSS, kNativeAa, limits);
    const auto start = SolveStartUpscaleSize(output, hd, choice, limits);
    Check(live.verdict == UpscaleSizeVerdict::kReady && live.render == native,
          "XeSS native AA accepts an output above 4K at a live change");
    Check(start.verdict == UpscaleSizeVerdict::kReady && start.render == native,
          "XeSS native AA accepts an output above 4K at startup");
  }
  const UpscaleExtent large_scene{5120, 2880};
  const auto large_quality = SolveUpscaleSize(Scale{94}, hd, Upscaler::kXeSS, kQuality,
                                              XeSSInputLimits{large_scene, large_scene, large_scene});
  Check(large_quality.verdict == UpscaleSizeVerdict::kReady && large_quality.render == large_scene,
        "XeSS searches the larger scene grid for a non-native mode");
}

void SceneSizeCallSites(const std::filesystem::path& gpu) {
  const auto check = [&](const char* file, std::string_view method, std::string_view call,
                         std::string_view use) {
    std::ifstream stream(gpu / file);
    const std::string text{std::istreambuf_iterator<char>(stream), {}};
    const auto start = text.find(method);
    const auto end = start == std::string::npos ? start : text.find("\n}", start);
    const auto body = end == std::string::npos ? std::string_view{}
                                               : std::string_view(text).substr(start, end - start);
    Check(body.contains(call) && body.contains(use) && !body.contains("RoundSceneRatio("),
          std::string(method) + " consumes the shared sizing result");
  };
  check("edram.cpp", "EdramTargets::DecideScene()", "SolveStartUpscaleSize(",
        "scene_scale_ = choice.scale");
  check("temporal.cpp", "TemporalSystem::RequestFor(", "SolveUpscaleSize(",
        "request.render_size[1] = sizing.render.height");
  check("temporal.cpp", "TemporalSystem::DlssModeSizes(", "SolveUpscaleSize(",
        "sizes.render[mode][1] = sizing.render.height");
  check("temporal.cpp", "TemporalSystem::SwitchPath(", "SolveUpscaleSize(",
        "SetScales(output, choice.scale, list)");
}

void XeSSStubStartup() {
  Check(XeSSSrProbeEnabled(true) && !XeSSSrProbeEnabled(false), "XeSS probe runs on Windows without a debug switch");
  Check(!um::HasStartupPath(Upscaler::kXeSS), "a disabled XeSS probe does not affect startup");
  for (const bool ended : {false, true}) {
    PublishXeSSProbe(true, ended);
    const auto available = GetUpscalerAvailability();
    Check(um::HasStartupPath(Upscaler::kXeSS, available.xess_probe_enabled) &&
              available.ProbeEnded(Upscaler::kXeSS) == ended && !available.CanRun(Upscaler::kXeSS),
          "an unfinished or refused XeSS probe does not enable drawing");
  }
  PublishXeSSProbe(true, false, true);
  Check(!GetUpscalerAvailability().CanRun(Upscaler::kXeSS), "an unfinished probe is not available");
  PublishXeSSProbe(true, true, true);
  Check(GetUpscalerAvailability().CanRun(Upscaler::kXeSS), "a successful XeSS probe is available");
  PublishXeSSProbe(true, true, false, XeSSSrReason::kDriver);
  Check(!GetUpscalerAvailability().CanRun(Upscaler::kXeSS) &&
            GetUpscalerAvailability().xess_reason == XeSSSrReason::kDriver,
        "a failed XeSS probe publishes its refusal reason");
  PublishXeSSProbe(false, false);
  Check(!GetUpscalerAvailability().xess_probe_enabled &&
            !GetUpscalerAvailability().CanRun(Upscaler::kXeSS), "shutdown clears the startup probe");
  const auto verdicts = SolveXeSSModeVerdicts(Scale{20}, {1280, 720}, [](UpscaleExtent, UpscaleMode mode)
      -> std::optional<XeSSInputLimits> {
    if (mode == UpscaleMode::kQuality) return std::nullopt;
    if (mode == UpscaleMode::kPerformance) return XeSSInputLimits{{557, 314}, {557, 314}, {1280, 720}};
    return XeSSInputLimits{{640, 360}, {640, 360}, {1280, 720}};
  });
  Check((verdicts.pending & (1u << uint32_t(UpscaleMode::kQuality))) &&
        (verdicts.refused & (1u << uint32_t(UpscaleMode::kPerformance))) &&
        !(verdicts.refused & (1u << uint32_t(UpscaleMode::kBalanced))),
        "XeSS modes distinguish pending, refused and supported sizes");
  PublishXeSSModeVerdicts(true, verdicts.refused, verdicts.pending);
  const auto modes = GetUpscalerAvailability();
  Check(modes.xess_modes_known && modes.xess_modes_refused == verdicts.refused &&
        modes.xess_modes_pending == verdicts.pending, "XeSS mode verdicts reach readers");
  PublishXeSSModeVerdicts(false);
}

#if defined(__APPLE__)
void MetalFxChoice() {
  Upscaler chosen = Upscaler::kOff;
  Check(ParseUpscaler("MetalFX", &chosen) && chosen == Upscaler::kMetalFx, "MetalFX setting parses");
  Check(std::string(UpscalerCvarValue(chosen)) == "metalfx" &&
        std::string(UpscalerName(chosen)) == "MetalFX", "MetalFX setting and name round trip");
  Check(um::HasStartupPath(chosen) && ModeRuns(chosen, UpscaleMode::kNativeAa) &&
        ModeRuns(chosen, UpscaleMode::kQuality) && !ModeRuns(chosen, UpscaleMode::kUltraQuality),
        "MetalFX startup and modes");
  PublishMetalFxAvailability(true, true);
  Check(GetUpscalerAvailability().CanRun(chosen), "MetalFX available after successful probe");
  PublishMetalFxAvailability(true, false);
  Check(!GetUpscalerAvailability().CanRun(chosen) && GetUpscalerAvailability().ProbeEnded(chosen),
        "MetalFX refusal is published");
  PublishMetalFxAvailability(false, false);
  PublishMetalFxAutoMode(UpscaleMode::kPerformance);
  Check(GetUpscalerAvailability().metalfx_auto_mode == UpscaleMode::kPerformance,
        "the automatic MetalFX mode reaches readers");
  PublishMetalFxAutoFps(30);
  Check(MetalFxAutoFpsLimit(60) == 30, "automatic MetalFX selects the 30 fps limit");
  PublishMetalFxAutoFps(60);
  Check(MetalFxAutoFpsLimit(30) == 30, "automatic MetalFX keeps a lower player limit");
  Check(MetalFxAutoFpsLimit(0) == 60, "automatic MetalFX caps an uncapped player limit");
  Check(MetalFxAutoFpsLimit(90) == 60, "automatic MetalFX lowers a higher player limit");
  Check(MetalFxAutoFpsLimit(58) == 58, "Auto keeps frame generation's lower cap");
  Check(MetalFxAutoFpsLimit(45) == 45, "Auto keeps a lower frame generation limit");
  Check(MetalFxAutoFpsLimit(0) == 60, "Auto caps uncapped player and frame generation limits");
  const auto fg = [](int32_t) { return 120; };
  const auto dlss = [](int32_t limit) { return limit; };
  const auto automatic = [](int32_t, int32_t other) { return MetalFxAutoFpsLimit(other); };
  const auto composed = [](int32_t limit) { return limit; };
  Check(mc::pacing::GuestFrameLimit(30, false, fg, dlss, automatic, composed) == 60,
        "guest hook applies the real Auto cap after frame generation");
  Check(mc::pacing::PresentFrameLimit(30, false, fg, dlss, automatic, composed) == 60,
        "present hook applies the real Auto cap after frame generation");
  Check(mc::pacing::ResolveFrameLimit(30, false, fg, dlss, automatic, composed) == 60,
        "Auto follows frame generation and lowers its cap to 60");
  const auto fg_58 = [](int32_t) { return 58; };
  Check(mc::pacing::ResolveFrameLimit(30, false, fg_58, dlss, automatic, composed) == 58,
        "frame generation's 58 fps cap replaces the player's 30 fps limit, as on main");
  const auto identity = [](int32_t limit) { return limit; };
  Check(mc::pacing::ResolveFrameLimit(30, false, identity, dlss, automatic, composed) == 30,
        "without frame generation Auto keeps the player's 30 fps cap");
  PublishMetalFxAutoFps(30);
  Check(mc::pacing::ResolveFrameLimit(60, false, fg_58, dlss, automatic, composed) == 30,
        "Auto may lower frame generation's own limit");
  PublishMetalFxAutoFps(60);
  Check(mc::pacing::ResolveFrameLimit(30, true, fg, dlss, automatic, composed) == 30,
        "the environment override bypasses Auto and frame generation");
  PublishMetalFxAutoFps(0);
  Check(MetalFxAutoFpsLimit(45) == 45, "manual MetalFX keeps the player's limit");
  Check(MetalFxAutoFpsLimit(120) == 120, "manual mode keeps the frame generation policy");
}
#endif

}  // namespace

void ApplyingWords() {
  Check(um::SwitchingShown(true, false) && !um::SwitchingShown(false, false), "a change being made says so");
  Check(!um::SwitchingShown(true, true) && !um::SwitchingShown(false, true), "a retry after a failure says nothing");
  Check(um::PanelSaysApplying(true, false), "the panel says a change is being applied");
  Check(!um::PanelSaysApplying(true, true) && !um::PanelSaysApplying(false, false),
        "no word without a change, or while there is no video memory room for it");
}

int main(int argc, char** argv) {
  TheTables();
  TheXeSSTable();
  TheUpscalerWords();
  TheModeWords();
  WhichModesRun();
  SavedSettingsAndStartup();
  PublishedWordsAndKeys();
  TheSceneSizeOfEachMode();
  SceneSizeParity();
  XeSSSceneSizes();
  XeSSCapturedSizes();
  XeSSOptimumBounds();
  SceneSizeCallSites(argc > 1 ? std::filesystem::path(argv[1])
                              : std::filesystem::path(__FILE__).parent_path());
  XeSSStubStartup();
  ApplyingWords();
#if defined(__APPLE__)
  MetalFxChoice();
#endif
  if (g_failed != 0) {
    std::printf("upscale_modes_test: %d of %d checks FAILED\n", g_failed, g_checks);
    return 1;
  }
  std::printf("upscale_modes_test: %d checks passed\n", g_checks);
  return 0;
}
