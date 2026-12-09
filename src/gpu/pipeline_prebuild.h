#pragma once
// ===========================================================================
// MCLA GPU renderer -- the pipeline prebuild (larecomp.exe --precache_pipelines)
// ===========================================================================
// The game precaches its pipelines at every start from a list (the starter list that ships in
// <exe>/assets plus what earlier sessions recorded, pipelines.h) on worker threads: on a first
// start with a cold driver that is minutes of compiling while the title already runs, and the
// draws that ask before a pipeline is ready are skipped ("pipeline pending"). This does the same
// work ahead of time, for the launcher's setup, in a process that has no window, no guest and no
// render thread:
//
//   Device (the one Startup would open) -> FrameRing -> BindlessHeap -> GuestLayout ->
//   ShaderStore (the pack the game attaches, and its HDR variants) -> Pipelines::PrecacheForSetup
//
// Plume needs no window to make a device: D3D12 never asks for one, and Vulkan checks a queue's
// present support only when a swap chain is made. The pipelines are made by the same code the
// game's workers run (Pipelines::BuildPrecached). Setup runs its workers at normal priority
// and drops each pipeline after building it to warm the driver cache and, when available on
// Vulkan, the persistent native pipeline cache.
//
// Guest list. Setup loads both APIs' saved records and the shipped starter list. An empty list
// returns kNoList. Otherwise setup prepares the selected API's guest list
// (cache/mcla_gpu_pipelines_<api>.bin) before checking the stamp or starting compilation. It
// reuses an up-to-date list without writing it and saves the merged records when a write is needed.
//
// Sample counts. The list holds each pipeline at the count its draw's targets had when it was
// recorded (the main view's 2 samples, the pause menu's and the map's 4, everything else 1). The
// images of the screen the game multisamples take the host's MSAA level instead
// (EdramTargets::HostSamplesAt: the setting's level, 1 while an upscaler runs), so a start at
// another level than the list's draws with pipelines no record has, and the first start would
// compile them while it plays. The prebuild therefore also makes, for every multisampled record,
// a copy at the count the saved settings give (StartSampleCounts: the MSAA level within what the
// device does, and 1 when an upscaler is the saved choice). Those copies are made and dropped like
// the rest; they are not written to the cache file (a level the player never uses would then be
// precached at every start). The game's own start makes the same copies for its precache
// (Pipelines::StartPersistence), on the precache's worker threads while the game starts, so a
// start without this step is covered too. A level chosen later is made by the game while it runs
// (Pipelines::PrebuildForLevel).
//
// Skipping. A stamp next to the cache file (cache/mcla_gpu_pipelines_<api>.stamp) says what the
// last prebuild was made for: this exe, the graphics API, the adapter and its driver version, the
// shader packs, the sample counts, and the list of pipelines. Once the guest list is ready, a
// matching stamp returns kUpToDate on D3D12 and on Vulkan when native persistence is unavailable.
// With native Vulkan persistence, a matching stamp and a loaded cache payload return kUpToDate.
// If a build saves only the Vulkan header, setup records that outcome and the native cache name
// in the stamp. That build returns kBuilt if publication succeeds. A repeat returns kNotNeeded
// when the stamp key and cache name match and setup loaded a valid header-only cache. In that
// case, the game prepares its pipelines at startup. Otherwise setup builds. The
// precache_pipelines_force option bypasses the stamp check once the guest list is ready.
//
// Publication. After joining its workers, setup requires at least one ready pipeline before
// publishing the build outputs. When native Vulkan persistence is available, setup explicitly
// requests a cache save before publishing the stamp. Otherwise it publishes the stamp directly.
// Setup returns kFailed with a reason in PrebuildResult if a required guest-list, Vulkan cache
// or stamp write fails, or if compilation finishes without a ready pipeline. The command line
// reports "failed" and exits 1.
// A failed stamp write can leave the guest list and native cache from this run in place. The game
// autosaves its pipeline records during play. Vulkan device teardown can save the native cache
// independently of setup's explicit publication, including on failure.
//
// Not covered: the renderer's own pipelines (resolve conversions, decode, host_precache.h; about
// 40 of them, 2 s on a warm driver cache): they need the resolve and texture components, which need
// guest memory. One builder thread makes them at the game's start. Nor the HDR scene variants of a
// pipeline no record names one for (the game picks them while HDR is on).
// ===========================================================================

#include <cstdint>
#include <functional>
#include <string>

namespace mcla::gpu {

struct PrebuildOptions {
  // "" or "auto": the backend graphics_backend would give the game (with its "auto" rules);
  // "d3d12" or "vulkan": that one. One backend per process: a launcher that wants both runs the
  // program twice.
  std::string backend;
  bool force = false;   // build even when the stamp says the cache is complete
  uint32_t threads = 0; // 0: all usable processors but one (at most 16)
};

// All called on the calling thread. May be empty.
struct PrebuildEvents {
  // Once the device exists: "D3D12" or "Vulkan", the adapter's name, its driver version in hex.
  std::function<void(const std::string& backend, const std::string& adapter,
                     const std::string& driver)>
      device;
  // A phase begins: how many steps it has (0 = unknown) and its name.
  std::function<void(uint32_t steps, const std::string& name)> phase;
  // Progress in the phase, about ten times a second at most.
  std::function<void(uint32_t done, uint32_t total)> step;
  // The prebuild's own words (why it builds or skips, what it found): level 0 info, 1 warn, 2 error.
  std::function<void(int level, const std::string& text)> log;
};

enum class PrebuildStatus : uint8_t {
  kBuilt,       // Setup made pipelines and published the preparation stamp.
  kUpToDate,    // The matching stamp and applicable cache allow setup to skip compilation.
  kNotNeeded,   // Setup is disabled or a matching Vulkan cache has only its header.
  kNoList,      // No usable guest pipeline records were loaded.
  kNoPack,      // failed: no shader pack to make the pipelines from
  kNoDevice,    // failed: no graphics device could be made (for the asked backend)
  kBadOption,   // failed: precache_pipelines_backend is not auto, d3d12 or vulkan, or not built in
  kStalled,     // failed: no pipeline finished for three minutes (the process must end at once)
  kFailed,      // Setup made no pipelines or a required publication failed.
  kNotReady,    // failed: the pipelines could not be started (a bug)
};
// The status as a line of the output: "ok", "up to date", ...
const char* PrebuildStatusName(PrebuildStatus status);
// True for the statuses that are fine for the launcher (exit code 0).
inline bool PrebuildSucceeded(PrebuildStatus status) {
  return status == PrebuildStatus::kBuilt || status == PrebuildStatus::kUpToDate ||
         status == PrebuildStatus::kNotNeeded || status == PrebuildStatus::kNoList;
}

struct PrebuildResult {
  PrebuildStatus status = PrebuildStatus::kNotReady;
  std::string text;          // plain English, one line
  std::string backend;       // "D3D12" / "Vulkan", empty before the device existed
  std::string adapter;
  uint32_t pipelines = 0;    // the list's size
  uint32_t copies = 0;       // copies at the start's MSAA level and 1 sample, on top of the list
  uint32_t failed = 0;       // of them, not made (their shader is missing or the driver refused)
  double seconds = 0;        // the build, not the skip
};

// Call it from the app's SetupEnvironment, where nothing else has started: the config is read
// (Enabled() decides the backend from it) and the shader packs are in place and current (the app
// checks the stamp; this attaches the pack the game would). Blocks until done; on kStalled it
// returns with threads of the driver still running and everything leaked on purpose, so the caller
// must end the process without running destructors that wait for them (std::_Exit).
PrebuildResult PrebuildPipelines(const PrebuildOptions& options, const PrebuildEvents& events);

}  // namespace mcla::gpu
