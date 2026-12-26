#pragma once
// ===========================================================================
// The denoiser setting and its pause-menu row.
// ===========================================================================
// One row on GRAPHICS > DISPLAY, after SHARPNESS: the GPU maker's ray tracing denoiser, ON / OFF (mcla_gpu_vendor_denoiser, live, saved), the way other PC games list it: who cleans the grain out of the
// noisy effects (the screen-space reflections, the ray traced reflections, the ray traced bounce light). It is shown only where this PC can run the maker's denoiser:
//   an RTX card                      DLSS RAY RECONSTRUCTION   ON = NVIDIA's DLSS Ray Reconstruction (this file and dlss_rr_rules.h), OFF = ours
//   a Radeon RX 9000, Windows 11     AMD FSR RAY REGENERATION  ON = AMD's FSR Ray Regeneration (ray_regen_rules.h and ray_regen_plan.h), OFF = ours
//   any other card, and the Xenia renderer: no row, and our own denoisers silently (RowFor).
// This header is every decision about the row that needs no device, so that denoiser_setting_test.cpp (and the pause menu, which includes it) can check them: the words, the gate that greys the row and what it
// says, which setting the plan reads, and the text for the launcher and the wiki. denoiser_setting.cpp holds the setting's live reads, the frame's snapshot the render thread publishes for the menu's thread,
// and the board where the effects say they are on.
//
// The player's row is mcla_gpu_vendor_denoiser (ON requests the vendor denoiser).
// A bare debug override from mcla_gpu_denoiser can change the frame's vendor plan.
// A scoped override leaves that plan in place and filters the named effect's claim.
//   OURS               our denoisers, always (the row OFF). Streamline's plugin is not asked for at the start, so nothing of RR costs memory or start time.
//   RR (the row ON)    the vendor's denoiser wherever it can run: an RTX card Streamline says supports it, DLSS as the upscaler, and an effect on that has a raw mode (a CONSUMER: dlss_rr_rules.h kConsumers).
//   AUTO (debug only)  Ray Reconstruction where an effect is on that RR is known to clean better than ours (kConsumers' auto_uses_rr: the A/B pictures say so); our denoisers everywhere else.
// Without a saved preference, DLSS Ray Reconstruction is on only from the RTX 40 series (DefaultForAdapter) and follows support there. It also requires DLSS and an active ray traced consumer. The plugin is loaded when Streamline starts so a preset can turn on
// that consumer live. AMD FSR Ray Regeneration's default follows the runtime's support verdict. Presets leave the toggle alone and select the effects the denoisers can use.
// Four effects have a raw mode: screen-space reflections, car ray-traced reflections, the city ray-traced fallback for screen-space reflections
// and the per-pixel bounce light pass (gi_apply.cpp). Each reports whether it is on through NoteConsumer.
// The menu switch applies on the next frame. RR prepares its context beside Super Resolution, which renders the frames in between.
// Super Resolution's. The one thing that is not live is the plugin itself: Streamline loads it at its start (a start with the row OFF leaves it out), so turning the row ON in such a game says " (RESTART)" and the
// usual "Restart now?" prompt follows.
//
// THE GATE (Gate, from NVIDIA's RTX UI Developer Guidelines, "DLSS Ray Reconstruction": disable where the hardware or the driver cannot run it, where Super Resolution is not on, where there is no ray traced
// content): the row is grey with its reason after the label, in the order the rules ask: " (N/A)" (the card or the driver cannot run RR, or this build has none), " (NEEDS DLSS)" (the upscaler is not DLSS),
// " (SETUP)" (the files are missing), " (FAILED)" (it failed in this session: Super Resolution goes on), " (NOT NEEDED)" (no effect that uses it is on). Two states keep the row ON and say a word: " (RESTART)" and
// " (APPLYING)" (RR's context is being made: several seconds the first time). A PC that is not an RTX card has no row at all (kHidden: the gate never says "no RTX GPU" to anyone).
//
// THE NAMES (NVIDIA's guidelines): "DLSS Ray Reconstruction" is the feature's name, with "DLSS" always attached; "It requires DLSS Super Resolution to be ON" and "a GeForce RTX graphics card"; its tooltip reads "Ray
// Reconstruction enhances image quality by generating high-quality pixels between sampled rays for intensive ray traced content. This feature requires a GeForce RTX graphics card." The row's label is
// "DLSS RAY RECONSTRUCTION" while it says nothing, and "DLSS RR" (NVIDIA's own abbreviation) in front of a reason (RowLabel): the whole name with a reason would make the page too wide (THE WIDTH).
//
// THE WIDTH. DISPLAY counts its widest label plus its widest value, both at most 41 characters together (pause_menu.cpp "Page width"), over EVERY row of the page, so a long label on this row costs every other row
// its values. The page's widest value is 17 ("PERFORMANCE (50%)", "ULTRA PERF. (33%)", "FSR 3.1 (NO ROOM)"), so no label may be over 24: "DLSS RAY RECONSTRUCTION" is 23 and "AMD FSR RAY REGENERATION" 24, and
// with a reason they are "DLSS RR (NEEDS DLSS)" 20 and "RAY REGEN (D3D12 ONLY)" 22. (The whole names with their reasons, 36 and 37, measure 53 and 54 against that page; denoiser_setting_test.cpp counts the page.)
//
// Header only, includes nothing of Plume, Streamline or ReXGlue. THREADING: pure functions; the declarations at the end are in denoiser_setting.cpp.
//
// The menu uses the full name while the row is quiet and a shorter name before a reason.
// ===========================================================================

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "denoiser_router.h"
#include "dlss_rr_rules.h"

namespace mcla::gpu::denoiser {

// ---------------------------------------------------------------------------
// the words and the two settings
// ---------------------------------------------------------------------------

// The stored words of the effective setting (the rules' own, rr::ParseDenoiser; "rr" is the vendor's denoiser whichever vendor: a saved setting survives a change of graphics card).
inline constexpr const char* kWords[3] = {"auto", "rr", "ours"};
// The player's row: a bool, ON = the vendor's denoiser, OFF = ours.
inline constexpr const char* kVendorCvarName = "mcla_gpu_vendor_denoiser";
// The debug chooser accepts bare route choices and choices scoped to a named effect.
inline constexpr const char* kCvarName = "mcla_gpu_denoiser";
inline constexpr const char* kChooserRow = "row";

// The row's labels (capitals, as the menu's font): the whole name while the row says nothing, the short one in front of a reason (THE WIDTH).
inline constexpr const char* kMenuLabel = "DLSS RAY RECONSTRUCTION";
inline constexpr const char* kMenuShortLabel = "DLSS RR";

constexpr size_t IndexOf(rr::Denoiser d) { return d == rr::Denoiser::kAuto ? 0 : (d == rr::Denoiser::kRr ? 1 : 2); }
constexpr const char* WordOf(rr::Denoiser d) { return kWords[IndexOf(d)]; }

// Whether the chooser overrides the frame's vendor preference.
inline bool IsOverride(std::string_view chooser) {
  const auto selection = ParseOverride(chooser);
  return selection && !selection->site && selection->choice != Choice::kRow;
}
// Resolve the vendor plan's global preference. A bare NRD request disables the vendor plan.
inline rr::Denoiser Effective(std::string_view chooser, bool vendor_row_on) {
  rr::Denoiser d = rr::Denoiser::kOurs;
  if (rr::ParseDenoiser(chooser, &d)) return d;
  if (chooser == "nrd") return rr::Denoiser::kOurs;
  return vendor_row_on ? rr::Denoiser::kRr : rr::Denoiser::kOurs;
}

struct Preference {
  rr::Denoiser setting;
  bool uses_default;
};

Override ReadOverride();

// A saved choice wins on every card; without one the card's default (DefaultForAdapter) stands.
inline Preference ResolvePreference(std::string_view chooser, std::optional<bool> saved, bool card_default = true) {
  return {Effective(chooser, saved.value_or(card_default)), !saved.has_value() && !IsOverride(chooser)};
}

// Whether the row is ON for a player who has not chosen, by the adapter's name. NVIDIA's Ray Reconstruction model costs far more on the RTX 20 and 30 series than on 40 and newer (a player's
// RTX 3060 at 2560x1440: 26 ms a frame with DLSS, 58 with Ray Reconstruction), so an RTX card starts OFF unless its name says RTX 40 or newer: four digits from 4000 up, or Ada or Blackwell.
// Quadro RTX 4000, 5000 and 6000 are Turing. A name that says neither starts OFF. A card without "RTX" in its name is not judged here (a Radeon's row keeps its own default).
inline bool DefaultForAdapter(std::string_view name) {
  if (!rr::NameLooksLikeRtx(name)) return true;
  std::string upper;
  for (const char c : name) upper += char(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
  if (upper.find("QUADRO") != std::string::npos) return false;
  if (upper.find("BLACKWELL") != std::string::npos || upper.find(" ADA") != std::string::npos) return true;
  size_t at = upper.find("RTX") + 3;
  while (at < upper.size() && upper[at] == ' ') ++at;
  size_t digits = 0;
  while (at + digits < upper.size() && upper[at + digits] >= '0' && upper[at + digits] <= '9') ++digits;
  return digits == 4 && upper[at] >= '4';
}

constexpr bool ToggleOn(std::optional<bool> saved, bool supported_default) {
  return saved.value_or(supported_default);
}

// Both vendor labels in the old menu used "rr". A saved "auto" leaves the new default in effect.
inline std::optional<bool> LegacyVendorPreference(std::string_view saved) {
  rr::Denoiser choice = rr::Denoiser::kOurs;
  if (!rr::ParseDenoiser(saved, &choice) || choice == rr::Denoiser::kAuto) return std::nullopt;
  return choice == rr::Denoiser::kRr;
}

// Which vendor's row this PC shows. Xenia's page filters this native-only row.
enum class VendorRow : uint8_t { kNone, kDlssRr, kRayRegen };
constexpr VendorRow RowFor(bool regen_listed, bool rtx) {
  if (regen_listed) return VendorRow::kRayRegen;
  return rtx ? VendorRow::kDlssRr : VendorRow::kNone;
}
constexpr const char* VendorName(VendorRow row) {
  switch (row) {
    case VendorRow::kRayRegen: return "amd";
    case VendorRow::kDlssRr: return "nvidia";
    default: return "none";
  }
}

// ---------------------------------------------------------------------------
// the gate
// ---------------------------------------------------------------------------

enum class Gate : uint8_t {
  kRuns,          // the row is on, nothing to say
  kStarting,      // on; Streamline has not finished starting, so what the PC can do is not known yet (nothing is said)
  kApplying,      // on; RR's context is being made (the frames are Super Resolution's meanwhile)
  kRestart,       // on; the plugin was left out of Streamline's start (the row said OFF) and loads at the next start
  kHidden,        // no row: the PC cannot run DLSS (not an NVIDIA RTX card). The menu does not list the row (RowFor), so no player sees this
  kNotAvailable,  // grey: this card or driver cannot run RR, this build has none, or the debug switch is off
  kNeedsDlss,     // grey: the upscaler is not DLSS (RR includes the upscale)
  kSetup,         // grey: the files are missing or fail their signature check
  kFailed,        // grey: RR failed in this session; Super Resolution goes on
  kNotNeeded,     // grey: no effect that uses RR is on
};
inline constexpr int kGateCount = 10;

constexpr bool RowEnabled(Gate g) { return g == Gate::kRuns || g == Gate::kStarting || g == Gate::kApplying || g == Gate::kRestart; }
// What the row says after its label (at most 13 characters: see THE WIDTH). " (RESTART)" is the word the pause menu's restart prompt looks for.
constexpr const char* RowSuffix(Gate g) {
  switch (g) {
    case Gate::kApplying: return " (APPLYING)";
    case Gate::kRestart: return " (RESTART)";
    case Gate::kNotAvailable: return " (N/A)";
    case Gate::kNeedsDlss: return " (NEEDS DLSS)";
    case Gate::kSetup: return " (SETUP)";
    case Gate::kFailed: return " (FAILED)";
    case Gate::kNotNeeded: return " (NOT NEEDED)";
    default: return "";
  }
}
// The row's label by state: the whole name while the row says nothing, "DLSS RR" before a reason (THE WIDTH).
constexpr const char* RowLabel(Gate g) { return RowSuffix(g)[0] == '\0' ? kMenuLabel : kMenuShortLabel; }
// The launcher's line under a grey row (plain words; nothing for a row that is on, except the restart).
constexpr const char* LauncherReason(Gate g) {
  switch (g) {
    case Gate::kApplying: return "DLSS Ray Reconstruction is being prepared";
    case Gate::kRestart: return "Applies after a restart";
    case Gate::kNotAvailable: return "Not available on this graphics card or driver";
    case Gate::kNeedsDlss: return "Needs DLSS as the upscaler";
    case Gate::kSetup: return "Setup needed: the DLSS Ray Reconstruction files are missing";
    case Gate::kFailed: return "DLSS Ray Reconstruction failed in this session; DLSS Super Resolution goes on";
    case Gate::kNotNeeded: return "No effect that uses it is on";
    default: return "";
  }
}

// What the menu knows, and what the renderer published (denoiser_setting.cpp Snapshot).
struct MenuInputs {
  bool dlss_listed = false;            // an NVIDIA RTX adapter
  bool dlss_unavailable = false;       // the DLSS probe finished without an available or recoverable path
  bool dlss_chosen = false;            // DLSS is the saved upscaler
  bool dlss_waits_for_restart = false; // ... and the game can run it only from the next start (Vulkan)
  bool dlss_needs_setup = false;       // DLSS's own files are missing
  rr::Facts facts;                     // what Streamline and the files said (dlss::RayReconstructionFacts)
  rr::DebugSwitch debug = rr::DebugSwitch::kRow;
  rr::Denoiser setting = rr::Denoiser::kOurs;  // the EFFECTIVE setting (Effective)
  uint32_t consumers_on = 0;           // rr::Consumer bits of the effects that are on now
  bool context_making = false;         // RR's context is asked for and not ready
};

// The row's state. The PC's reasons are asked of the plan's own rules (rr::SelectDenoiser) with an effect made up, the setting forced to RR and the frame's needs met, so the row and the plan can
// never disagree about what the PC can do; then the one thing the rules cannot know here, whether an effect that uses RR is on.
inline Gate GateOf(const MenuInputs& m, const rr::ConsumerTable& table = rr::kConsumers) {
  if (!m.dlss_listed) return Gate::kHidden;
  if (m.dlss_unavailable || m.debug == rr::DebugSwitch::kOff) return Gate::kNotAvailable;
  // The saved upscaler is DLSS but the game runs it from the next start (Vulkan): the restart the UPSCALING row offers brings it, and the plugin with it. Said only where this row is not OFF.
  if (m.dlss_chosen && m.dlss_waits_for_restart) return m.setting == rr::Denoiser::kOurs ? Gate::kRuns : Gate::kRestart;
  if (!m.dlss_chosen) return Gate::kNeedsDlss;
  if (m.dlss_needs_setup) return Gate::kSetup;
  // With no effects providing a raw mode, the game does not request the plugin.
  if (m.debug == rr::DebugSwitch::kRow && !rr::AnyRawModeBuilt(table)) return Gate::kNotNeeded;
  rr::PlanInputs in;
  in.setting = rr::Denoiser::kRr;
  in.debug = m.debug;
  in.facts = m.facts;
  in.upscaler_is_dlss = true;
  in.consumers_active = true;
  in.consumers_any = true;
  in.guides_ready = true;
  in.room_ok = true;
  switch (rr::SelectDenoiser(in).why) {
    case rr::Why::kRrOn:
    case rr::Why::kProbeOnly:
      break;
    case rr::Why::kStreamlineNotRunning: return Gate::kStarting;
    case rr::Why::kNotLoaded: return m.setting == rr::Denoiser::kOurs ? Gate::kRuns : Gate::kRestart;
    case rr::Why::kFilesMissing: return Gate::kSetup;
    case rr::Why::kRrFailed: return Gate::kFailed;
    case rr::Why::kUpscalerNotDlss: return Gate::kNeedsDlss;
    default: return Gate::kNotAvailable;  // not supported, a build without RR, the switch off
  }
  // Under the debug switch "on" (and probe) the consumer rule is lifted, as in the plan.
  if (m.debug == rr::DebugSwitch::kRow && !rr::AnyConsumerOn(m.consumers_on, table)) return Gate::kNotNeeded;
  return m.context_making ? Gate::kApplying : Gate::kRuns;
}

// ---------------------------------------------------------------------------
// the launcher and wiki can use the same setting text.
// ---------------------------------------------------------------------------

// NVIDIA's tooltip for the feature (RTX UI Developer Guidelines, "UI Tooltip or Setting Description"), word for word.
inline constexpr const char* kNvidiaTooltip =
    "Ray Reconstruction enhances image quality by generating high-quality pixels between sampled rays for intensive ray traced content. This feature requires a GeForce RTX graphics card.";
inline constexpr const char* kLauncherLabel = "DLSS Ray Reconstruction";
// The line under the row: what the row is, in NVIDIA's words for the feature and ours for the rest.
inline constexpr const char* kLauncherDescription =
    "Cleans the grain out of the ray traced and reflected light. DLSS Ray Reconstruction enhances image quality by generating high-quality pixels between sampled rays for intensive ray traced content; it "
    "also does the upscaling, so it needs DLSS as the upscaler and a GeForce RTX graphics card. It takes a lot of time on RTX 20 and 30 series cards, so it starts off there. Off uses the game's own cleanup.";
// DLSS Ray Reconstruction's credit line, beside DLSS's (NVIDIA's trademark notice: "NVIDIA, the NVIDIA logo, GeForce and DLSS are trademarks or registered trademarks of NVIDIA Corporation").
inline constexpr const char* kCreditLine = "NVIDIA DLSS Ray Reconstruction, NVIDIA Corporation. NVIDIA, DLSS and GeForce are trademarks of NVIDIA Corporation.";

// ---------------------------------------------------------------------------
// what the renderer publishes (denoiser_setting.cpp)
// ---------------------------------------------------------------------------

// The frame's snapshot for the menu's thread: written once a frame by the temporal system, read by any thread.
struct Snapshot {
  bool valid = false;           // the temporal system has made a plan at least once
  rr::DebugSwitch debug = rr::DebugSwitch::kRow;  // mcla_gpu_dlss_rr as the plan read it
  rr::Facts facts;
  bool upscaler_is_dlss = false;
  bool context_making = false;
  bool default_on = false;      // support and the RT consumer are ready, independent of frame guides or memory
  rr::Plan plan;
};
void Publish(const Snapshot& snapshot);
Snapshot Current();
// The render thread honors bare debug overrides from the environment, command line or live controls.
// ApplyPlayerConfig migrates legacy saved values to the player toggle.
std::optional<bool> PlayerPreference();
Preference ReadPreference();
rr::Denoiser Setting();
bool RtxAdapter();
// An effect with a raw mode reports once per frame from the render thread. on indicates whether the effect runs in that frame.
void NoteConsumer(rr::Consumer consumer, bool on);
uint32_t ConsumersOn();

}  // namespace mcla::gpu::denoiser
