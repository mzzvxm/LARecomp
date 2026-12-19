#pragma once

#include <rex/input_keys.h>
#include <rex/settings_registry.h>

namespace mcla::ui {

// 0.10 ran UI binds before layer-0 listeners and marked the event handled, so
// the game keyboard and device-state listeners never saw those presses. 0.11
// delivers them to listeners first and runs the binds afterward. The listeners
// skip these presses to keep shortcuts out of the game. Read the registered
// chords on the UI thread for key-down events only.
inline bool IsBoundKey(rex::VirtualKey key, rex::KeyModifiers modifiers) {
  for (rex::SettingBase* setting : REX_SETTINGS().Enumerate("ui.bind")) {
    auto chord = rex::ParseKeyChord(setting->GetText());
    if (chord && chord->key != rex::VirtualKey::kNone && chord->key == key && chord->modifiers == modifiers)
      return true;
  }
  return false;
}

} // namespace mcla::ui

namespace larecomp::keyboard {
inline bool KeyIsUiShortcut(int key) {
#ifndef REXGLUE_HAS_XEO3_TARGET
  return key > 0 && key < 256 &&
         mcla::ui::IsBoundKey(static_cast<rex::VirtualKey>(key), rex::KeyModifiers::kNone);
#else
  (void)key;
  return false;
#endif
}
}
