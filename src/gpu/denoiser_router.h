#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "denoiser_history.h"
#include "dlss_rr_rules.h"

namespace mcla::gpu::denoiser {

enum class Site : uint8_t {
  kBounce, kCityReflections, kWorldAo, kCitySun, kLocalShadows, kCarReflections, kCarAo, kCarSun, kCount,
};
inline constexpr std::array<std::string_view, size_t(Site::kCount)> kSiteNames = {
    "bounce", "city-reflections", "world-ao", "city-sun", "local-shadows", "car-reflections", "car-ao", "car-sun",
};

enum class Choice { kRow, kAuto, kVendor, kOwned, kNrd };

struct Override {
  Choice choice = Choice::kRow;
  std::optional<Site> site;

  constexpr Choice For(Site effect) const { return !site || *site == effect ? choice : Choice::kRow; }
};

constexpr std::optional<Override> ParseOverride(std::string_view text) {
  std::optional<Site> site;
  if (const auto separator = text.find(':'); separator != text.npos) {
    const auto name = text.substr(0, separator);
    for (size_t i = 0; i < kSiteNames.size(); ++i) {
      if (kSiteNames[i] == name) site = Site(i);
    }
    if (!site) return std::nullopt;
    text.remove_prefix(separator + 1);
  }
  if (text == "row" && !site) return Override{};
  if (text == "auto") return Override{Choice::kAuto, site};
  if (text == "rr") return Override{Choice::kVendor, site};
  if (text == "ours") return Override{Choice::kOwned, site};
  if (text == "nrd") return Override{Choice::kNrd, site};
  return std::nullopt;
}

constexpr bool AllowsVendor(Choice choice, bool auto_trusted) {
  return choice != Choice::kOwned && choice != Choice::kNrd && (choice != Choice::kAuto || auto_trusted);
}

template <typename Modes>
struct VendorClaim {
  Site site;
  bool auto_trusted;
  rr::RawWhy Modes::* reason;
};

// Bare choices are folded into the frame plan by the vendor before it issues claims.
template <typename Modes, size_t N>
constexpr Modes ScopeVendorClaims(Override chooser, Modes modes, const VendorClaim<Modes> (&claims)[N]) {
  if (chooser.site) {
    for (const auto& claim : claims) {
      if (!AllowsVendor(chooser.For(claim.site), claim.auto_trusted)) {
        modes.*claim.reason = rr::RawWhy::kPlanOurs;
      }
    }
  }
  return modes;
}

enum class Route { kFallback, kOwned, kNrd, kRayReconstruction, kRayRegeneration, kRaw };
// kFailed: the effect could not start, or its dispatcher declined the frame. Three in a row end it for the session.
enum class StartAttempt { kNone, kReady, kFailed };

// A device that repeatedly cannot start an effect is unavailable for the session.
class StartLatch {
 public:
  bool Observe(StartAttempt attempt, uint32_t width, uint32_t height) {
    if (latched_ || attempt == StartAttempt::kNone) return false;
    if (attempt == StartAttempt::kReady) {
      failures_ = 0;
      return false;
    }
    if (width != width_ || height != height_) failures_ = 0;
    width_ = width;
    height_ = height;
    if (++failures_ < 3) return false;
    latched_ = true;
    return true;
  }
  bool unavailable() const { return latched_; }
  void Reset() { *this = {}; }

 private:
  uint32_t width_ = 0, height_ = 0, failures_ = 0;
  bool latched_ = false;
};
// Names each cause of a failure once. The first time a text is passed it returns true, so the log carries one line a cause.
// A session meets a handful of texts; a flood of new ones is no cause and is not named.
class ReasonLog {
 public:
  bool First(std::string_view reason) {
    for (const auto& seen : seen_) {
      if (seen == reason) return false;
    }
    if (seen_.size() >= kMaxReasons) return false;
    seen_.emplace_back(reason);
    return true;
  }
  void Reset() { seen_.clear(); }

 private:
  static constexpr size_t kMaxReasons = 32;
  std::vector<std::string> seen_;
};

// Debug fault injection for the NRD dispatcher (mcla_gpu_nrd_fault_every and mcla_gpu_nrd_fault_burst): in a period of `every`
// frames the first `burst` frames refuse their descriptor set. `every` of 0 is off; a burst of 3 is three failed frames in a row.
constexpr bool InjectedNrdFault(uint64_t frame, uint32_t every, uint32_t burst) {
  return every != 0 && frame % every < burst;
}

enum class Reason {
  kNoInputs, kForcedOwned, kReplayRaw, kVendorAccepted, kVendorDeclined, kVendorIneligible, kVendorRawFallback,
  kNoAdapter, kNrdUnavailable, kMissingGuides, kNrdStartFailed, kNrdRecordFailed,
  kNrdAccepted, kPending, kDropped, kOwnedFailed, kSigmaKernelLimit,
};

constexpr const char* Name(Route route) {
  switch (route) {
    case Route::kFallback: return "fallback";
    case Route::kOwned: return "owned";
    case Route::kNrd: return "nrd";
    case Route::kRayReconstruction: return "rr";
    case Route::kRayRegeneration: return "ray-regen";
    case Route::kRaw: return "raw";
  }
  return "fallback";
}

constexpr const char* Name(Reason reason) {
  switch (reason) {
    case Reason::kNoInputs: return "no-rt-inputs";
    case Reason::kForcedOwned: return "forced-owned";
    case Reason::kReplayRaw: return "replay-raw";
    case Reason::kVendorAccepted: return "vendor-accepted";
    case Reason::kVendorDeclined: return "vendor-declined";
    case Reason::kVendorIneligible: return "vendor-ineligible";
    case Reason::kVendorRawFallback: return "vendor-declined-after-raw-compose";
    case Reason::kNoAdapter: return "no-nrd-adapter";
    case Reason::kNrdUnavailable: return "nrd-unavailable";
    case Reason::kMissingGuides: return "missing-nrd-guides";
    case Reason::kNrdStartFailed: return "nrd-start-failed";
    case Reason::kNrdRecordFailed: return "nrd-record-failed";
    case Reason::kNrdAccepted: return "nrd-submitted";
    case Reason::kPending: return "awaiting-submit";
    case Reason::kDropped: return "recording-dropped";
    case Reason::kOwnedFailed: return "owned-did-not-record";
    case Reason::kSigmaKernelLimit: return "sigma-kernel-limit";
  }
  return "no-rt-inputs";
}

constexpr bool IsVendor(Route route) {
  return route == Route::kRayReconstruction || route == Route::kRayRegeneration;
}

constexpr bool RequestsVendor(Choice choice) {
  return choice != Choice::kOwned && choice != Choice::kNrd;
}

// An available NRD adapter is the normal non-vendor route. Replay recording
// keeps its own explicitly selected input and filter.
constexpr bool RequestsNrd(Choice choice, bool replay = false) {
  return choice != Choice::kOwned && !replay;
}

// Once Ray Reconstruction has requested the raw bounce, that frame cannot
// also record NRD; a late vendor refusal leaves the already composed raw input.
constexpr bool RequestsBounceNrd(Choice choice, bool replay, bool rr_raw) {
  return RequestsNrd(choice, replay) && !(rr_raw && RequestsVendor(choice));
}

constexpr bool NeedsBounceJitter(bool capture, bool pixel_wanted, Choice choice) {
  return capture || (pixel_wanted && RequestsNrd(choice));
}

struct Inputs {
  Choice choice = Choice::kRow;
  bool usable = false;
  Route vendor = Route::kFallback;
  bool vendor_eligible = false;  // Both the frame's claim and the site's own eligibility must hold.
  bool has_adapter = false;
  bool component_ready = false;
  bool guides_ready = false;
  bool replay_raw = false;
};

struct Plan {
  Route wanted = Route::kFallback;
  Route vendor_attempt = Route::kFallback;
  bool try_nrd_after_vendor = false;
  Reason otherwise = Reason::kNoInputs;
};

constexpr Plan Select(const Inputs& in) {
  if (!in.usable) return {};
  if (in.replay_raw) return {Route::kRaw, Route::kFallback, false, Reason::kReplayRaw};
  if (in.choice == Choice::kOwned) return {Route::kOwned, Route::kFallback, false, Reason::kForcedOwned};
  const bool wants_vendor = RequestsVendor(in.choice) && IsVendor(in.vendor);
  const Route wanted = wants_vendor ? in.vendor : (in.has_adapter || in.choice == Choice::kNrd ? Route::kNrd : Route::kOwned);
  const Route vendor = wants_vendor && in.vendor_eligible ? in.vendor : Route::kFallback;
  const Reason no_adapter = !wants_vendor ? Reason::kNoAdapter
      : in.vendor_eligible ? Reason::kVendorDeclined : Reason::kVendorIneligible;
  const Reason why = !in.has_adapter ? no_adapter
      : !in.component_ready ? Reason::kNrdUnavailable : Reason::kMissingGuides;
  return {wanted, vendor, in.has_adapter && in.component_ready && in.guides_ready, why};
}

enum class VendorResult { kDeclined, kAccepted, kRawComposed };
enum class NrdResult { kStartFailed, kRecordFailed, kRecorded };
enum class Submission { kPending, kSubmitted, kDropped };

struct Outcome {
  VendorResult vendor = VendorResult::kDeclined;
  NrdResult nrd = NrdResult::kStartFailed;
  bool owned = false;
  bool raw = false;
  Submission submission = Submission::kPending;
};

struct Result {
  Route wanted = Route::kFallback;
  // A missing used route means nothing has been confirmed for this recording.
  std::optional<Route> used;
  Reason reason = Reason::kNoInputs;
  bool replace_nrd = false;
};

constexpr Result Complete(const Plan& plan, const Outcome& out) {
  const bool vendor_accepted = IsVendor(plan.vendor_attempt) && out.vendor == VendorResult::kAccepted;
  const bool raw_composed = plan.vendor_attempt == Route::kRayReconstruction && out.vendor == VendorResult::kRawComposed;
  const bool attempted_nrd = plan.try_nrd_after_vendor && !vendor_accepted && !raw_composed;
  if (out.submission == Submission::kPending) return {plan.wanted, {}, Reason::kPending};
  if (out.submission == Submission::kDropped) {
    return {plan.wanted, {}, Reason::kDropped, attempted_nrd && out.nrd != NrdResult::kStartFailed};
  }
  if (vendor_accepted) return {plan.wanted, plan.vendor_attempt, Reason::kVendorAccepted};
  if (raw_composed) return {plan.wanted, Route::kRaw, Reason::kVendorRawFallback};
  if (attempted_nrd && out.nrd == NrdResult::kRecorded) return {plan.wanted, Route::kNrd, Reason::kNrdAccepted};
  const bool replace_nrd = attempted_nrd && out.nrd == NrdResult::kRecordFailed;
  if (plan.wanted == Route::kRaw && out.raw) return {plan.wanted, Route::kRaw, Reason::kReplayRaw};
  if (plan.wanted == Route::kFallback) return {plan.wanted, Route::kFallback, Reason::kNoInputs};
  if (!out.owned) {
    if (attempted_nrd) return {plan.wanted, Route::kFallback,
        out.nrd == NrdResult::kStartFailed ? Reason::kNrdStartFailed : Reason::kNrdRecordFailed, replace_nrd};
    if (plan.wanted == Route::kNrd && plan.otherwise == Reason::kMissingGuides)
      return {plan.wanted, Route::kFallback, Reason::kMissingGuides};
    return {plan.wanted, Route::kFallback, Reason::kOwnedFailed, replace_nrd};
  }
  const Reason why = !attempted_nrd ? plan.otherwise : out.nrd == NrdResult::kStartFailed ? Reason::kNrdStartFailed : Reason::kNrdRecordFailed;
  return {plan.wanted, Route::kOwned, why, replace_nrd};
}

struct Handoff {
  bool changed = false;
  bool restart_owned = false;
  denoiser_history::Cause nrd = denoiser_history::Cause::kNone;
};

// Apply once per accepted submission, or when a recording is discarded. Pending
// work has no used route. The caller retains the previous confirmed route.
constexpr Handoff HistoryChange(std::optional<Route> previous, const Result& result) {
  using denoiser_history::Cause;
  if (result.reason == Reason::kDropped) return {false, true, result.replace_nrd ? Cause::kDiscarded : Cause::kNone};
  const bool changed = previous && result.used && previous != result.used;
  const auto nrd = result.replace_nrd ? Cause::kRecordFailed : changed && (previous == Route::kNrd || result.used == Route::kNrd) ? Cause::kRoute : Cause::kNone;
  return {changed, changed && result.used != Route::kOwned, nrd};
}

}  // namespace mcla::gpu::denoiser
