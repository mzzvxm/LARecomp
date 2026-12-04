// Check of the upscalers' saved words, startup and live state, mode tables and ratios.
// It runs without a device or a vendor runtime.
//
//   cmake --build <build dir> --target larecomp_upscale_modes_test     (src/gpu/CMakeLists.txt)
//   <build dir>/src/gpu/larecomp_upscale_modes_test
//
// The expected values are the vendors' own (AMD's ratios 1, 1.5, 1.7, 2, 3; NVIDIA's DLSS sizes: quality 66.7%, balanced 58%, performance
// 50%, ultra performance 33.3%), written out here again on purpose, so a change in the header alone fails here. The scene's size is
// render_scale.h's ChooseSceneScale of the output's scale and the mode's ratio, on the grid of twentieths with a floor of 0.5x; the
// rows below are what a live change of the mode moves the scene's images to at 720p, 1080p, 1440p and 4K.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "render_scale.h"
#include "settings/generated/settings_gpu.h"
#include "temporal_backend.h"
#include "upscale_modes.h"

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
const Upscaler kChoices[] = {Upscaler::kOff, Upscaler::kFsr31, Upscaler::kFsr4, Upscaler::kDlss, Upscaler::kXeSS};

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
  const char* shown[] = {"OFF", "FSR 3.1", "FSR 4", "DLSS", "XeSS"};
  const char* saved[] = {"off", "fsr31", "fsr4", "dlss", "xess"};
  const std::optional<size_t> fsr_slots[] = {std::nullopt, 0, 1, std::nullopt, std::nullopt};
  for (size_t i = 0; i < std::size(kChoices); ++i) {
    Upscaler back = Upscaler::kFsr4;
    CheckN(uint32_t(kChoices[i]), i, std::string("the stored ordinal of ") + shown[i]);
    Check(std::string(UpscalerCvarValue(kChoices[i])) == saved[i] &&
              ParseUpscaler(saved[i], &back) && back == kChoices[i],
          std::string("the saved word of ") + shown[i] + " parses back");
    Check(std::string(UpscalerName(kChoices[i])) == shown[i], std::string("the name of ") + shown[i]);
    Check(um::HasStartupPath(kChoices[i]) == (i > 0 && i < 4),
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
  const size_t expected_counts[] = {0, 5, 5, 5, 7};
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
        default: break;
      }
      Check(ReadUpscalerSettings().mode == mode, "saved provider mode reaches renderer settings");
    }
  }
  save(mcla_gpu_xess_mode, "ultra_quality_plus");
  Check(!PeekStartUpscale().decided, "startup has yet to publish its choice");
  // Even a PC with all the existing providers available cannot run XeSS.
  PublishUpscalerAvailability(true, true, true);
  PublishDlssAvailability(true, true, false, false);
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
  // The scene is drawn at ChooseSceneScale(output, ratio): twentieths, nearest step, never below 0.5x.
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
      {"720p (1x)", 20, {20, 13, 12, 10, 10}, {20, 13, 12, 10, 10}},  // ultra performance 6.67 is below the floor: brought up to 10
  };
  for (const Output& o : outputs) {
    for (size_t i = 0; i < 5; ++i) {
      const SceneScaleChoice f = ChooseSceneScale(Scale{o.n}, um::InfoOf(Upscaler::kFsr31, kModesInOrder[i]).ratio);
      const SceneScaleChoice d = ChooseSceneScale(Scale{o.n}, um::InfoOf(Upscaler::kDlss, kModesInOrder[i]).ratio);
      CheckN(f.scale.n, o.fsr[i], std::string("FSR scene scale at ") + o.name + ", mode " + um::kFsrModes[i].cvar);
      CheckN(d.scale.n, o.dlss[i], std::string("DLSS scene scale at ") + o.name + ", mode " + um::kDlssModes[i].cvar);
    }
  }
  // Native AA draws the scene at the output's own size; every other mode draws it smaller.
  for (const Output& o : outputs) {
    Check(ChooseSceneScale(Scale{o.n}, um::kFsrModes[0].ratio).scale.n == o.n, std::string("native AA is the output's scale at ") + o.name);
  }
  // A live change from one mode to another is a move of the scene's images from one of these scales to the other (SwitchPath): the
  // scales are different for different modes, so the move is never a no-op, and going back lands on the same scale as the first time.
  const Scale quality = ChooseSceneScale(Scale{30}, um::kFsrModes[1].ratio).scale;
  const Scale perf = ChooseSceneScale(Scale{30}, um::kFsrModes[3].ratio).scale;
  Check(quality != perf, "quality and performance are different scales at 1080p");
  Check(ChooseSceneScale(Scale{30}, um::kFsrModes[1].ratio).scale == quality, "back to quality: the same scale");
  // The same mode on another output is another scale: the window or the render scale moving makes the scene move too.
  Check(ChooseSceneScale(Scale{40}, um::kFsrModes[1].ratio).scale != quality, "quality at 1440p is another scale than at 1080p");
}

}  // namespace

int main() {
  TheTables();
  TheXeSSTable();
  TheUpscalerWords();
  TheModeWords();
  WhichModesRun();
  SavedSettingsAndStartup();
  PublishedWordsAndKeys();
  TheSceneSizeOfEachMode();
  if (g_failed != 0) {
    std::printf("upscale_modes_test: %d of %d checks FAILED\n", g_failed, g_checks);
    return 1;
  }
  std::printf("upscale_modes_test: %d checks passed\n", g_checks);
  return 0;
}
