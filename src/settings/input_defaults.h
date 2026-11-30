#pragma once

namespace larecomp::settings {

template <typename SetDefault>
void ApplyInputDefaults(SetDefault set_default) {
  // The local profile is signed in on slot 0. Any controller can play and save through that slot.
  set_default("hid.shared_pads", "true");

  // Native keyboard input is always available. The SDK's emulation would also send those keys as pad buttons.
  set_default("hid.mnk_mode", "false");
  set_default("hid.mnk_mouse", "false");
}

}  // namespace larecomp::settings
