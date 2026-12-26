// MCLA GPU renderer -- the denoiser setting: the effective word as the render thread reads it, the frame's snapshot for the pause menu's thread, and the board where the effects say they are on. See denoiser_setting.h.

#include "denoiser_setting.h"

#include <atomic>
#include <mutex>

#include "device.h"
#include "gpu.h"
#include "gpu_class.h"
#include "live_text.h"
#include "settings/larecomp_settings.h"

namespace mcla::gpu::denoiser {

namespace {

// The render thread's copy of the debug chooser.
LiveText& Chooser() {
  static LiveText text("mcla_gpu_denoiser");
  return text;
}

std::mutex g_mutex;
Snapshot g_snapshot;
std::atomic<uint32_t> g_consumers{0};

}  // namespace

std::optional<bool> PlayerPreference() {
  const auto& toggle = larecomp::settings::mcla_gpu_vendor_denoiser;
  if (toggle.GetLayer() == rex::SettingLayer::kDefault) return std::nullopt;
  return toggle.Get();
}

Preference ReadPreference() {
  namespace ls = larecomp::settings;
  // A saved chooser value is legacy player data. ApplyPlayerConfig maps it to the bool.
  const bool debug_override = ls::mcla_gpu_denoiser.GetLayer() >= rex::SettingLayer::kEnvironment;
  const auto* device = MachineFactsDevice();
  // Before the renderer is up the card is not known here: the plugin is then asked for as for a new card, and the frames' own reads of the setting have the card.
  const bool card_default = !device || !device->device() || DefaultForAdapter(device->description().name);
  return ResolvePreference(debug_override ? Chooser().Get() : kChooserRow, PlayerPreference(), card_default);
}

Override ReadOverride() {
  if (larecomp::settings::mcla_gpu_denoiser.GetLayer() < rex::SettingLayer::kEnvironment) return {};
  return ParseOverride(Chooser().Get()).value_or(Override{});
}

rr::Denoiser Setting() { return ReadPreference().setting; }

bool RtxAdapter() {
  const auto* device = MachineFactsDevice();
  if (!device || !device->device()) return false;
  const auto& adapter = device->description();
  return uint32_t(adapter.vendor) == gpu_class::kVendorNvidia && rr::NameLooksLikeRtx(adapter.name);
}

void Publish(const Snapshot& snapshot) {
  std::lock_guard lock(g_mutex);
  g_snapshot = snapshot;
  g_snapshot.valid = true;
}

Snapshot Current() {
  std::lock_guard lock(g_mutex);
  return g_snapshot;
}

void NoteConsumer(rr::Consumer consumer, bool on) {
  const uint32_t bit = rr::ConsumerBit(consumer);
  if (on) {
    g_consumers.fetch_or(bit, std::memory_order_relaxed);
  } else {
    g_consumers.fetch_and(~bit, std::memory_order_relaxed);
  }
}

uint32_t ConsumersOn() { return g_consumers.load(std::memory_order_relaxed); }

}  // namespace mcla::gpu::denoiser
