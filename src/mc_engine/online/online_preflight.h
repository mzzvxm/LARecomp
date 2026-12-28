#pragma once
// One shared online version preflight and failed-join re-query, pure (no SDK,
// ImGui or platform includes). Every caller reads the same reason words and
// player-facing sentences from online_version.h; tests can drive it with a
// fake lookup or a fake relay.
#include <string>

#include "online_version.h"

namespace larecomp::online_version {

inline constexpr const char* kVersionTooOldReason = "version_too_old";
inline constexpr const char* kVersionTooNewReason = "version_too_new";

inline constexpr const char* VersionFailureReason(Fit fit) {
    if (fit == Fit::kTooOld) return kVersionTooOldReason;
    if (fit == Fit::kTooNew) return kVersionTooNewReason;
    return nullptr;
}

inline constexpr const char* VersionFailureReason(const Range& range) {
    return VersionFailureReason(Compare(Spoken(range), range));
}

struct PreflightResult {
    const char* reason = nullptr;   // nullptr when the relay fits or is an old relay
    const char* message = nullptr;  // the player-facing sentence when reason != nullptr

    explicit constexpr operator bool() const { return reason != nullptr; }
};

inline constexpr PreflightResult PreflightForFit(Fit fit) {
    return PreflightResult{VersionFailureReason(fit), Message(fit)};
}

inline constexpr PreflightResult PreflightForRange(const Range& range) {
    return PreflightForFit(Compare(Spoken(range), range));
}

// Runs a range lookup and returns the refusal. Use on worker threads or at
// startup; never with the uncached network query on the UI or guest thread.
template <typename Lookup>
inline PreflightResult Preflight(Lookup&& lookup) {
    return PreflightForRange(lookup());
}

// After a join failed: run the lookup (a fresh range query, never the cache),
// and if the game no longer fits overwrite *reason and *message with the
// version failure. Returns false and leaves both untouched otherwise.
template <typename Lookup>
inline bool VersionFailureAfterJoin(Lookup&& lookup, std::string* reason, std::string* message) {
    const PreflightResult refusal = Preflight(lookup);
    if (!refusal) return false;
    if (reason) *reason = refusal.reason;
    if (message) *message = refusal.message;
    return true;
}

}  // namespace larecomp::online_version
