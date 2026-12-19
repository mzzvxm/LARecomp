#pragma once

#include "mc_engine/modloader/mod_session_setting.h"
#include "larecomp_log.h"

namespace larecomp::mods {

inline SessionCount& ActiveSession() {
  // Keep it alive through shutdown, when other threads may still log.
  static auto* count = new SessionCount(WithoutMods(), [](size_t n) {
    LARECOMP_APP_INFO("[mods] active: {}", n);
  });
  return *count;
}

inline void NoteActiveMod(std::string_view mod) {
  if (!mod.empty()) ActiveSession().Accept(std::string("mod:") + std::string(mod));
}

inline void NoteActiveSource(std::string_view source) {
  if (!source.empty()) ActiveSession().Accept(std::string("source:") + std::string(source));
}

}  // namespace larecomp::mods
