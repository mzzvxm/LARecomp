#pragma once

#include "mc_engine/modloader/mod_session_setting.h"
#include "larecomp_log.h"

namespace larecomp::mods {

inline SessionCount& ActiveSession() {
  // Keep it alive through shutdown, when other threads may still log.
  static auto* count = [] {
    const bool without_mods = WithoutMods();
    if (without_mods) LARECOMP_APP_INFO("[mods] route policy: {}", RoutePolicy(without_mods));
    return new SessionCount(without_mods, [](size_t n) { LARECOMP_APP_INFO("[mods] active: {}", n); }, true,
                            [](std::string_view source) {
                              LARECOMP_APP_WARN("[mods] loaded in a clean session: {}", source);
                            });
  }();
  return *count;
}

inline void NoteActiveMod(std::string_view mod) {
  if (!mod.empty()) ActiveSession().Accept(ModFolderOrigin(mod));
}

inline void NoteActiveSource(std::string_view source) {
  if (!source.empty()) ActiveSession().Accept(std::string("source:") + std::string(source));
}

}  // namespace larecomp::mods
