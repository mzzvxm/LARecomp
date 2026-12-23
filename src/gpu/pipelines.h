#pragma once
// ===========================================================================
// MCLA GPU renderer -- graphics pipelines of the guest draws
// ===========================================================================
// A PipelineKey is the content of a
// pipeline -- shader identities and spec variants, input layout, topology
// class, target formats and sample count, blend per target, depth/stencil,
// raster state -- with no pointer in it, canonicalized so equal states give
// equal keys (the lessons reblue's pipeline cache encodes):
//   - a target the pixel shader does not write, or whose write mask is 0,
//     gets no blend and mask 0 (the hardware leaves it untouched; D3D12 would
//     write undefined values for a missing SV_Target);
//   - *_COLOR factors in the alpha equation become *_ALPHA;
//   - MIN/MAX are declared with ONE/ONE: the host ignores the factors there,
//     and the source factor the Xenos applies before MIN/MAX goes to the
//     shader (g_BlendPremult*, constants.h);
//   - a copy blend (ONE, ZERO, ADD on both equations) is "blend off";
//   - depth and stencil state are zeroed when depth/stencil are off;
//   - the stencil reference is not in the key: every pipeline has it dynamic and the draw puts it
//     on the command list (stencil_ref.h; Plume's setStencilReference), so draws that differ only
//     by it share a pipeline (three references per state were measured, 24.3);
//   - the depth bias is dynamic where the device has it (Vulkan always,
//     D3D12 with options16 and Plume's Agility SDK build), as reblue does, and
//     part of the key otherwise;
//   - the pixel shader's ALPHA_TEST variant (contract v6: the one whose
//     coverage depends on alpha) only for an alpha test the shader can run as
//     "alpha >= threshold" (constants.h AlphaTest), alpha to coverage, or
//     both; every other draw keeps variant 0, which has no discard or
//     SV_Coverage of its own and so keeps the host's early depth/stencil test.
// Disabled blending is declared as the copy blend (ONE, ZERO, ADD): Plume
// translates every field whether blending is on or not, and UNKNOWN is not a
// valid D3D12 or Vulkan value.
// What the host cannot express is reported once per kind: a constant blend
// factor (the host default is used: Plume's setBlendConstants could set the guest's per draw, nothing does yet),
// separate back-face stencil masks or reference (one set of masks in a D3D12 pipeline, one reference
// on the list), point fill, an alpha
// test function that is not a lower bound, alpha test or alpha to coverage on
// a pixel shader compiled without the variant. Both faces culled is not a
// failure: the draw has no effect (the caller skips it).
//
// Pipelines are kept for the life of the renderer. One nobody made ahead is
// made on the render thread when the draw that needs it may not be left out,
// and by a builder thread when it may (background builds, below).
//
// Persistence (mcla_gpu_pipeline_cache): every pipeline
// created is recorded -- its key, with the input layout by content (the
// session's InputLayout::id means nothing to the next one) -- and the records
// go to cache/mcla_gpu_pipelines_<backend>.bin beside the executable, the
// earlier ones first, read back at the next StartPersistence (when the shader pack is
// attached: the records are checked against it). They are written on
// Shutdown and during play (Autosave), so a crash or a killed process keeps
// what the session had seen by then. A starter list ships in <executable>/assets
// (mcla_pipelines.bin, built with tools/pipelines/pipeline_list.py; the pack's own
// folder does not matter) and is read after them, so a first start precaches what
// play usually needs.
// Precache: workers make the records' pipelines ahead of use, in the
// file's order; Get takes one that is ready, waits for one being made, and
// makes one no worker has taken yet itself (the workers then skip it). A
// pipeline is taken only for a layout equal to its record's, byte for byte.
// Session layouts with other ids and the same content share a persistent key,
// and so the pipeline: the later keys alias the first one's.
// With fewer than 12 usable processors the workers start in boot mode (boot_mode_, kBootBoostBelow):
// more of them, at normal priority, following the render thread through the list.
//
// Background builds: a pipeline nobody precached cost 20 to 150 ms on the
// render thread when a draw first needed it (measured, RTX 5080, cold driver
// cache), and about 50 such misses were left in a cold 3 minute drive after
// the starter list. When Get misses it asks the Scene (Deferral) whether the
// draw may be left out for now: only a draw into targets the game draws into
// in every frame, so that the next frame's draw puts back what the skipped one
// left out (scene.h, MaySkipForPipeline). Then the key goes to the builder
// threads -- the precache workers, who take these before the rest of their
// list -- and Get returns null with *pending set. The Scene skips the draw,
// counts it apart from a failure and does not memoize the null. The next Get
// for the key finds the build still going (pending again) or finished (taken:
// the render thread moves the pipeline into pipelines_, as it does for a
// precached one). A key that has a precache record is moved to the front of
// the workers' queue instead of being made here. A draw that may not be
// skipped keeps the old way: a build under way is waited for, never made
// twice; one no worker has begun is made here, and the worker drops it. A
// build that fails in the background is reported once and stays null, like one
// that failed here. A finished build nobody asks for again is taken at the end
// of the frame (EndFrame), so it is recorded and persists like any other.
//
// A draw whose key adds a variant of the light stack to the game's own shader (the headlight's word, the G-buffer's planes: variant_wait.h) is not left to that rule:
// it has the game's own pipeline to draw with, so the Scene asks with a Deferral that always says yes and walks a ladder of keys (the full key, the key without the
// planes, the key without the headlight) while the build runs. The lit world draws all write the stencil, which the rule refuses, so before this every variant of
// them was made on the render thread: 41 to 52 pipelines in one frame at the first night, 211 to 276 at the G-buffer's first frames (3 to 17 s, the freeze watchdog).
// UI sharpening can use the already adopted guest pipeline with the same
// blend, stencil, targets and alpha specialization through the end of the
// guest frame. If the guest pipeline is absent, the lookup needs the exact key.
//
// While a capture runs (sync_builds.h: the debug cvar mcla_gpu_sync_builds, or capture mode's
// SetCaptureActive) no draw may be left out: MaySkip says no whatever the Deferral answers, so every
// lookup above takes the old way for a draw that may not be skipped -- waits for a build under way,
// makes one nobody has begun here -- and a lookup the Deferral would have left out is timed and counted
// (sync_builds.h's "[gpu] capture sync" lines). The key's own lookup is unchanged otherwise.
//
// Live MSAA level (PrebuildForLevel): a pipeline's sample count is its draw's targets' host
// samples, which the MSAA level sets for an image of the screen the guest multisamples
// (EdramTargets::HostSamplesAt). A draw whose targets take the level says so (PipelineInputs::
// msaa_guest_samples), and the first time its pipeline is had it is remembered apart from its
// sample count. When the level is about to change, one copy per remembered pipeline at the new
// level's sample count is handed to the builder threads at a lower priority than anything a draw
// is waiting for (the queue after urgent_, before the precache list); the caller waits for them
// (PrebuildWaiting) and only then changes the targets, so no frame draws with a pipeline that is
// not there. A copy a draw asks for before it is ready is moved up to urgent_ like any other
// pending build. A copy is taken (and recorded for the next start) by the first draw that asks for
// it, not at the end of the frame like other background builds: copies for a level the player went
// back from leave nothing in the cache file.
//
// Level seeds (level_seeds.h): the copies above are for pipelines the session has drawn. A pipeline it has
// not drawn yet (the map, a race, a shop when the player changed the setting in free roam) first
// appeared at the new level with no copy, and was made when its draw asked (10 to 50 ms cold). So the same
// call also converts the records of the saved lists with more than one sample (the startup MSAA rule)
// to the new level's sample count and hands them to the builder threads as seeds: after the urgent work,
// the copies above and the precache list (seed_), on all the steady workers but one, never in boot mode,
// and never waited for by the switch. A draw takes a seed like a precache entry (TakePrecached through
// seeds_by_key_) and then records it; a seed nobody asks for is recorded by nothing. Memory: one level's
// seeds at a time (a call for another level drops the untaken ones of the old), at most
// level_seeds::kMaxSeeds, and only while the video memory in use stays under 80% of the OS's budget; they
// are let go above 85% (SeedFrame) and when the precache stops.
//
// Command line prebuild (larecomp.exe --precache_pipelines, pipeline_prebuild.h): the launcher
// runs the same precache before the first start, with no render thread and no guest
// (PrecacheForSetup): the same files are read, the same workers make the same pipelines, only more
// of them, at normal priority, each dropped as soon as it is made so the driver can cache it.
// Setup prepares the guest list before making pipelines.
// It also makes a copy of every multisampled record at the sample counts the start's MSAA level
// asks for (SetupOptions::level_samples: the setting's level, 1 under an upscaler), which is what
// PrebuildForLevel would hand the builders at runtime. The loaded base keys also supply the
// render state for shader variants selected by the startup settings. These copies are made, not recorded.
//
// StartPersistence queues the same copies and the precache workers make them in the list's order, each right after
// the record it was made from. A draw takes one like any other entry; a copy that a draw took is
// recorded then (RecordStored), so a level the player never draws with leaves nothing in the cache
// file. Without them a first start at another level than the list's (MSAA 4 or off, an upscaler's
// 1 sample) made hundreds of pipelines while it played.
//
// Threading: the render thread; the builder threads (the precache workers)
// touch only the entries and requests they were handed, the ShaderStore
// (GetShader locks) and the device; the autosave thread publishes its snapshot
// and hands back the result. The render thread owns requests_ and the `asked` fields
// of the entries; a request goes to the workers through urgent_ (work_mutex_)
// and comes back through its state and pipeline under precache_mutex_. A hit
// in pipelines_ takes no lock.
// ===========================================================================

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <plume_render_interface.h>

#include "backend.h"
#include "draw_state.h"
#include "input_layout.h"
#include "key_guard.h"
#include "level_seeds.h"
#include "precache_queue.h"
#include "shaders.h"
#include "shutdown_rules.h"
#include "sync_build_log.h"
#include "sync_builds.h"

namespace mcla::gpu {

class Device;
class GuestLayout;

struct PipelineKey {
  uint64_t vs = 0;
  uint64_t ps = 0;  // 0 = no pixel shader (depth only)
  uint32_t vs_variant = 0;
  uint32_t ps_variant = 0;
  uint32_t input_layout = 0;
  uint32_t topology = 0;      // plume::RenderPrimitiveTopology
  uint32_t sample_count = 1;
  uint32_t color_count = 0;
  uint32_t color_format[kColorTargetCount] = {};  // plume::RenderFormat
  uint32_t depth_format = 0;
  // Per target: enable | src | dst | op | srcA | dstA | opA | mask, 4 bits each.
  uint32_t blend[kColorTargetCount] = {};
  uint32_t depth = 0;    // enable | write | func
  uint32_t stencil = 0;  // enable | func, fail, zpass, zfail front; func, fail, zpass back (4 bits)
  uint32_t stencil_masks = 0;  // read | write, 8 bits each; bits 16-23 the reference (0: it is on the command list, stencil_ref.h); back depth fail at 24
  uint32_t raster = 0;   // cull | front ccw | fill | depth clip
  int32_t depth_bias = 0;  // static depth bias only (0 with the dynamic one)
  float slope_scaled_depth_bias = 0.0f;
  uint32_t reserved = 0;  // keeps the struct free of padding: it is hashed and compared as bytes

  bool operator==(const PipelineKey& o) const { return std::memcmp(this, &o, sizeof(*this)) == 0; }
};
// The key is hashed (PipelineKeyHash) and compared (==) as bytes, and the cache file stores it as bytes: no padding, and
// every member set by a default-constructed key (BuildKey starts from PipelineKey{}). It holds a float, so the size is
// checked against the members added up: vs, ps | vs_variant, ps_variant, input_layout, topology, sample_count, color_count |
// color_format[] | depth_format | blend[] | depth, stencil, stencil_masks, raster, depth_bias, slope_scaled_depth_bias, reserved.
// The float is kept canonical (key_guard::CanonicalZero): a -0.0 slope is the same pipeline as +0.0 and the same bytes.
static_assert(key_guard::SizeIsMemberSum<PipelineKey>(2 * sizeof(uint64_t) +
                                                       sizeof(uint32_t) * (6 + kColorTargetCount + 1 + kColorTargetCount + 7)),
              "PipelineKey is hashed and compared as bytes: it must have no padding (key_guard.h)");
static_assert(sizeof(PipelineKey) == 104, "PipelineKey is the cache file's record: 104 bytes (tools/pipelines/pipeline_list.py KEY_SIZE)");
static_assert(key_guard::AllMembersSet<PipelineKey>(), "every PipelineKey member needs a default initializer (key_guard.h)");

struct PipelineKeyHash {
  size_t operator()(const PipelineKey& k) const;
};

// The blend words of a key (PipelineKey::blend), 4 bits per field: enable, src, dst, op, srcA, dstA,
// opA, write mask. The UI layer split (frame_layers.h) reads them to tell a draw it can separate and
// changes the alpha part.
inline uint32_t PackBlend(const plume::RenderBlendDesc& b) {
  return uint32_t(b.blendEnabled) | (uint32_t(b.srcBlend) << 4) | (uint32_t(b.dstBlend) << 8) |
         (uint32_t(b.blendOp) << 12) | (uint32_t(b.srcBlendAlpha) << 16) |
         (uint32_t(b.dstBlendAlpha) << 20) | (uint32_t(b.blendOpAlpha) << 24) |
         (uint32_t(b.renderTargetWriteMask) << 28);
}

inline plume::RenderBlendDesc UnpackBlend(uint32_t v) {
  plume::RenderBlendDesc b;
  b.blendEnabled = (v & 0xF) != 0;
  b.srcBlend = plume::RenderBlend((v >> 4) & 0xF);
  b.dstBlend = plume::RenderBlend((v >> 8) & 0xF);
  b.blendOp = plume::RenderBlendOperation((v >> 12) & 0xF);
  b.srcBlendAlpha = plume::RenderBlend((v >> 16) & 0xF);
  b.dstBlendAlpha = plume::RenderBlend((v >> 20) & 0xF);
  b.blendOpAlpha = plume::RenderBlendOperation((v >> 24) & 0xF);
  b.renderTargetWriteMask = uint8_t((v >> 28) & 0xF);
  return b;
}

// What a draw needs besides the key to create its pipeline.
struct PipelineInputs {
  const ShaderStore::Entry* vs = nullptr;
  const ShaderStore::Entry* ps = nullptr;
  const InputLayout* input_layout = nullptr;
  // The draw's targets take the host's MSAA level (EdramTargets::HostSamplesFollowLevel): their
  // guest sample count, 2 or 4; 0 for any other draw. Only for Pipelines::Get, which remembers the
  // pipeline of such a draw for PrebuildForLevel.
  uint32_t msaa_guest_samples = 0;
};

// The polygon offset of a draw in host units.
struct DepthBias {
  int32_t constant = 0;
  float slope = 0.0f;
  // A large guest offset, as the share of the viewport's depth range it takes instead of a host bias (depth_offset_rules.h).
  float range_shift = 0.0f;
  bool operator==(const DepthBias& o) const { return constant == o.constant && slope == o.slope && range_shift == o.range_shift; }
};

// The inputs BuildKey reads from the draw. Shader entries and layouts are
// immutable for the session. The backend's bias capabilities are fixed at
// Initialize. WantedFeatures is sampled once and passed to the full builder.
struct PipelineBuildSignature {
  const ShaderStore::Entry* vs = nullptr;
  const ShaderStore::Entry* ps = nullptr;
  const InputLayout* layout = nullptr;
  uint32_t wanted_features = 0;
  plume::RenderPrimitiveTopology topology{};
  plume::RenderFormat depth_format{};
  bool polygonal = false;
  bool depth_bound = false;
  xe::MSAASamples msaa{};
  xe::DepthRenderTargetFormat guest_depth_format{};
  struct Color {
    plume::RenderFormat format{};
    uint32_t blend = 0;
    uint32_t write_mask = 0;
    bool bound = false;
    bool operator==(const Color&) const = default;
  };
  std::array<Color, kColorTargetCount> colors{};
  uint32_t mode = 0;
  uint32_t depth_control = 0;
  uint32_t stencil = 0;
  uint32_t stencil_bf = 0;
  uint32_t color_control = 0;
  uint32_t sc_mode = 0;
  uint32_t clip = 0;
  uint32_t alpha_ref = 0;
  std::array<uint32_t, 4> poly_offset{};
  bool operator==(const PipelineBuildSignature&) const = default;

  static PipelineBuildSignature From(const XenosState& state, const PipelineInputs& inputs,
                                     plume::RenderPrimitiveTopology topology, bool polygonal,
                                     const plume::RenderFormat (&formats)[kColorTargetCount],
                                     plume::RenderFormat depth_format, uint32_t wanted_features) {
    PipelineBuildSignature key;
    key.vs = inputs.vs;
    key.ps = inputs.ps;
    key.layout = inputs.input_layout;
    key.wanted_features = wanted_features;
    key.topology = topology;
    key.depth_format = depth_format;
    key.polygonal = polygonal;
    key.depth_bound = state.depth_bound;
    key.msaa = state.msaa;
    key.guest_depth_format = state.depth_format;
    for (uint32_t i = 0; i < kColorTargetCount; ++i) {
      const ColorTargetState& color = state.color[i];
      key.colors[i] = {formats[i], color.blend.value, color.write_mask, color.bound};
    }
    key.mode = uint32_t(state.mode.edram_mode);
    key.depth_control = state.depth_control.value;
    key.stencil = state.stencil.value;
    key.stencil_bf = state.stencil_bf.value;
    key.color_control = state.color_control.value;
    key.sc_mode = state.sc_mode.value;
    key.clip = uint32_t(state.clip.clip_disable);
    key.alpha_ref = std::bit_cast<uint32_t>(state.alpha_ref);
    key.poly_offset = std::bit_cast<std::array<uint32_t, 4>>(state.poly_offset);
    return key;
  }
};

// Why BuildKey refused a draw.
enum class KeyResult : uint8_t {
  kOk,
  kNoEffect,       // both faces culled: nothing of the draw survives
  kEdramMode,      // an EDRAM mode other than colour+depth or depth only (reported)
  kColorGap,       // colour targets with a gap below a bound one (reported)
};

// An already adopted fallback may stand in for the requested key. `used`
// tells Scene to bind the guest shader's constants for the draw.
struct ReadyFallback {
  PipelineKey key;
  bool used = false;
};

// What Get asks on a miss: may the frame continue while a builder makes the
// pipeline? `check` returns the draw rule's decision for the sync-build log.
// A capture requires the exact pipeline, and `kind` identifies the lookup
// when its time is counted in the capture log.
//
// `has_fallback`: the draw has another pipeline to draw with when this one cannot be made (a key that adds the headlight's word or the G-buffer's planes to the
// game's own shader: variant_wait.h). Then a build that FAILED is final for the key: it is not made again on the render thread (a precache entry that failed on a
// worker would otherwise be tried once more here, for a pipeline that fails the same), and it is logged once, with its error, whatever the cap on the other
// failures' lines. Get then answers null and not pending, and the caller takes the fallback.
struct Deferral {
  sync_build_log::Background (*check)(const void* context) = nullptr;
  const void* context = nullptr;
  sync_builds::Kind kind = sync_builds::Kind::kGuestDraw;
  bool has_fallback = false;
  ReadyFallback* ready_fallback = nullptr;  // optional UI PSO, used only if already available
};

class Pipelines {
 public:
  Pipelines() = default;
  ~Pipelines();
  Pipelines(const Pipelines&) = delete;
  Pipelines& operator=(const Pipelines&) = delete;

  // Takes the device, the layout and the shader store (which may still be pending: its Find
  // then returns null and no draw reaches the pipelines). Starts nothing: no cache is read and
  // no thread runs until StartPersistence.
  void Initialize(Device& device, const GuestLayout& layout, ShaderStore& shaders);
  // The second half of the start, once the shader pack is attached (the records are checked
  // against it, and the precache workers call GetShader): reads the cache file and the starter
  // list, then starts the precache. Called right after Initialize when a pack was in place at
  // start, and from the main thread after the pack was built and attached otherwise; with the
  // guest not drawing yet. A second call does nothing.
  void StartPersistence(ShaderStore& shaders);
  // The sample counts the next start draws the images of the screen the game multisamples with
  // (EdramTargets::HostSamplesAt): the MSAA setting's level within what the device can do, and 1
  // when an upscaler is the saved choice (whether this PC can run it is the game's probe's to say,
  // so both are listed). StartPersistence and the command line prebuild make a copy of every
  // multisampled record at these counts (MakeStartupCopies).
  static std::vector<uint32_t> StartSampleCounts(Device& device);
  // The GPU must be idle.
  void Shutdown();
  void RequestPrecacheStop();
  bool Autosaving() const {
    return autosave_.load(std::memory_order_acquire) != PipelineAutosave::kIdle;
  }
  // Stop taking new work and save the records already used in this session.
  // Keeps the worker handles and their inputs alive until fast process exit.
  size_t StopForProcessExit();

  // Fills `key` (and the draw's depth bias, which the caller sets on the list
  // when it is dynamic) from the draw. `topology` is the host's (after any
  // conversion); `polygonal` the guest primitive's (topology.h IsPolygonal),
  // which decides culling, fill mode and the face whose polygon offset applies.
  // Anything but kOk: the draw is skipped.
  KeyResult BuildKey(const XenosState& state, const PipelineInputs& inputs,
                     plume::RenderPrimitiveTopology topology, bool polygonal,
                     const plume::RenderFormat (&color_formats)[kColorTargetCount],
                     plume::RenderFormat depth_format, PipelineKey& key, DepthBias& bias);

  void SetDrawMemo(bool enabled) { draw_memo_enabled_ = enabled; }
  struct DrawMemoProfile {
    DrawMemoStats build_key;
    DrawMemoStats get;
  };
  DrawMemoProfile TakeDrawMemoProfile() {
    const DrawMemoProfile stats = draw_memo_profile_;
    draw_memo_profile_ = {};
    return stats;
  }

  // True when every pipeline takes its depth bias from the command list.
  bool dynamic_depth_bias() const { return dynamic_depth_bias_; }

  // The pipeline for `key`: made on first use, or taken from a thread that made
  // it. Null when creation failed (logged once per key) or, with *pending set,
  // when a builder thread is making it and `deferral` said the draw may be left
  // out: the caller skips the draw, does not remember the null, and asks again
  // for the next draw with the key. Without `deferral` and `pending` the call
  // never returns pending.
  plume::RenderPipeline* Get(const PipelineKey& key, const PipelineInputs& inputs,
                             const Deferral* deferral = nullptr, bool* pending = nullptr);
  void NoteSkippedDraw(const PipelineKey& key) { skipped_draws_[key].Note(frame_); }

  // The host MSAA level is about to become `level` (1, 2, 4 or 8): hands the builder threads one copy,
  // at the sample count `level` gives it, of every pipeline Get was asked for with
  // PipelineInputs::msaa_guest_samples set (the sample count is `level`, also where it is more or
  // fewer than the guest's: 1 is OFF and an upscaler, over the game's 2 sample layout). A pipeline that is already there, queued or being made for another reason is not
  // made again. Render thread. Calling it again for the same or another level starts a new count.
  struct LevelPrebuild {
    uint32_t known = 0;    // pipelines remembered (draws into targets that take the level)
    uint32_t present = 0;  // ... whose copy at `level` was there already or needs nothing made
    uint32_t queued = 0;   // copies handed to the builders by this call
    uint32_t waiting = 0;  // copies, this call's or earlier ones, not finished yet
    // The level seeds (level_seeds.h), which no switch waits for: records of the saved lists with more
    // than one sample, converted to `level`.
    uint32_t seed_sources = 0;  // such records
    uint32_t seeds = 0;         // seeds handed to the builders by this call
    uint32_t seed_present = 0;  // sources that have a copy, a twin or a pipeline at `level` already
    uint32_t seed_limited = 0;  // copies left out by the cap or the video memory's room
  };
  // `from_level`: the level in force (0 when not known): the seeds recorded at its sample count go first.
  LevelPrebuild PrebuildForLevel(uint32_t level, uint32_t from_level = 0);
  // `level` is the one in force and no change is asked for (every frame, MsaaLevel): the seeds of another
  // level (a change that was asked for and taken back before it was made) are let go. A level that was
  // switched to keeps its seeds.
  void NoteLevelInForce(uint32_t level) {
    if (seed_level_ != 0 && seed_level_ != level) {
      DropSeeds("the level stayed");
    }
  }
  // Copies of the last PrebuildForLevel not finished yet (being made or waiting for a thread); the seeds are
  // not counted. 0: the targets may change. A copy that failed counts as finished: its draws are made (and the
  // failure reported) the usual way.
  uint32_t PrebuildWaiting() const;

  // Once a frame (a guest present), on the render thread: counts the frame,
  // takes the background builds that finished, and Autosave.
  void EndFrame();

  // Once a frame, on the render thread: writes the records to the file when
  // there are new ones and the last write was a while ago. The file is written
  // on another thread.
  void Autosave();

  struct Stats {
    uint64_t created = 0;      // on the render thread, at draw time
    uint64_t failed = 0;
    uint64_t create_ns = 0;
    uint64_t precache_taken = 0;    // made by a worker, ready when asked for
    uint64_t precache_waits = 0;    // ... being made when asked for: waited
    uint64_t precache_wait_ns = 0;
    uint64_t precache_claimed = 0;  // in the file, no worker at it yet: made here
    uint64_t shared = 0;            // keys whose persistent key another key's pipeline serves
    // Background builds. A key is pending from the first draw skipped for it
    // (a key of the precache list that no worker had finished counts too) to the
    // take; the wait is counted in frames (EndFrame).
    uint64_t pending_keys = 0;        // handed to the builders, or moved up their queue
    uint64_t pending_draws = 0;       // lookups answered "pending": the draw was skipped
    uint64_t pending_taken = 0;       // pending keys taken ready
    uint64_t pending_frames_sum = 0;  // frames from the first skip to the take, summed
    uint64_t pending_frames_max = 0;  // ... and the longest
    uint64_t background_taken = 0;    // of the taken, made for a key no record named
    // What stayed on the render thread, and why.
    uint64_t request_waits = 0;       // waited for a background build of a key no record named
    uint64_t request_wait_ns = 0;
    uint64_t made_here_new = 0;       // made here: nobody had begun it, no waiting
    uint64_t made_here_retry = 0;     // made here again after a background build failed
    // A key with a fallback (Deferral::has_fallback) whose build failed: the key (logged once, also in `failed`), and the draws that took the game's own
    // pipeline because of it (NoteVariantFailedDraw; counted when the draw falls back, whether or not the game's own key then draws; a draw that waits for a build under way is not counted).
    uint64_t variant_failed = 0;
    uint64_t variant_fallback_draws = 0;
  };
  Stats TakeStats();
  bool PendingDraws() const;
  // A draw took the game's own pipeline because the build of its variant FAILED (Get: null, not pending). Render thread.
  void NoteVariantFailedDraw() { ++stats_.variant_fallback_draws; }
  size_t size() const { return pipelines_.size(); }

  // --- the command line prebuild (pipeline_prebuild.h) --------------------------------------------
  // The list a prebuild works on: the records of this API's file, the other API's and the starter
  // list that the pack has the shaders for, and a hash of their keys (what a stamp binds).
  struct SetupList {
    size_t records = 0;
    size_t copies = 0;   // derived keys for startup shader variants and sample counts
    uint64_t hash = 0;   // of the records' keys, then the copies'
  };
  struct SetupOptions {
    // Worker threads; 0 = every usable processor but one, at most kSetupMaxThreads.
    uint32_t threads = 0;
    // The sample counts of the images of the screen the game multisamples that the next start
    // draws with (EdramTargets::HostSamplesAt: the MSAA setting's level, and 1 when an upscaler
    // is the saved choice). For every record whose key has more than one sample, a copy at each
    // of these counts that no record has is made too (what PrebuildForLevel makes at runtime when
    // the level changes); the cache file does not get the copies. Empty: no additional sample counts.
    std::vector<uint32_t> level_samples;
    // Called once after the guest list is ready and before compilation. Return false to skip
    // compilation. May be empty (always build).
    std::function<bool(const SetupList&)> wanted;
    // Called from the thread that called PrecacheForSetup, about every 100 ms while the workers
    // build: pipelines finished of the list's size. May be empty.
    std::function<void(uint32_t done, uint32_t total)> progress;
  };
  enum class SetupOutcome : uint8_t {
    kNotReady,   // not initialized, or persistence started already
    kDisabled,   // mcla_gpu_pipeline_cache is off: the game reads and writes no cache
    kNotWanted,  // `wanted` said no
    kEmpty,      // nothing is listed (no starter list and no cache file)
    kListSaveFailed,  // this API's pipeline list needed an update and could not be saved
    kBuilt,      // every pipeline of the list was tried and the records are in this API's file
    kStalled,    // no pipeline finished for kSetupStallSeconds: the workers are left running, the
                 // caller must end the process without joining them (and not destroy this object)
  };
  struct SetupResult {
    SetupOutcome outcome = SetupOutcome::kNotReady;
    SetupList list;
    uint32_t threads = 0;
    uint32_t ready = 0;   // made (the copies included)
    uint32_t failed = 0;  // not made (shader missing or refused, logged; the game fails the same)
    double seconds = 0;
  };
  static constexpr uint32_t kSetupMaxThreads = 16;
  static constexpr uint32_t kSetupStallSeconds = 180;
  // The second half of the start for a process that draws nothing: instead of StartPersistence.
  // Reads the files, saves any missing records to this API's file, asks `wanted`, then makes every
  // pipeline of the list on the workers (waiting for them here). The device, layout and attached
  // shader pack (and its HDR variants, if wanted) must be in place, as for StartPersistence.
  // Runs once per object with periodic and shutdown guest-list saves disabled.
  SetupResult PrecacheForSetup(ShaderStore& shaders, const SetupOptions& options);
  // This API's cache file; set once the files were read.
  const std::filesystem::path& cache_path() const { return cache_path_; }

 private:
  // An input layout by content, the persistent stand-in of InputLayout::id:
  // the elements (their semantic names owned by names_) and slots, and the
  // hash of their serialized form.
  struct StoredLayout {
    uint64_t hash = 0;
    std::vector<plume::RenderInputElement> elements;
    std::vector<plume::RenderInputSlot> slots;
  };
  // A pipeline the game asked for, as the file keeps it: the key with
  // input_layout | reserved << 32 = its layout's hash.
  struct Record {
    PipelineKey key;
    uint32_t layout = 0;  // index in stored_layouts_
  };

  void Report(uint32_t kind, const char* what);
  // The layout's content as written to the file (and hashed).
  static void SerializeLayout(const plume::RenderInputElement* elements, size_t element_count,
                              const plume::RenderInputSlot* slots, size_t slot_count,
                              std::vector<uint8_t>& out);
  // The stored layout of a session layout (made on first use).
  uint32_t StoreLayout(const InputLayout& layout);
  void RecordPipeline(const PipelineKey& key, const InputLayout& layout);
  // The same for a layout already stored (RecordPipeline's second half).
  void RecordStored(const PipelineKey& key, uint32_t stored);
  void LoadRecords();
  static uint32_t UsableProcessors();
  // Reads one cache file and adds the records it holds that are not known
  // yet; a file with any fault adds nothing. `zero_bias` zeroes the static
  // depth bias of its keys (another API's file read by one with a dynamic
  // bias). Returns the records added.
  size_t LoadFile(const std::filesystem::path& path, Backend backend, bool zero_bias);
  // Records are append-only within a persistence session.
  struct CacheGeneration {
    size_t records = 0;
    uint64_t warm_order = 0;

    bool NeedsSave(const CacheGeneration& saved) const {
      return records != saved.records || (warm_order != 0 && warm_order != saved.warm_order);
    }
  };
  CacheGeneration CurrentCacheGeneration(bool prioritize_slow) const;
  // The file's bytes for the records as they are now.
  std::vector<uint8_t> SerializeRecords(bool prioritize_slow) const;
  bool WriteCacheFile(const std::vector<uint8_t>& bytes, size_t records, size_t layouts) const;
  enum class CacheSaveResult { kUnchanged, kWritten, kFailed };
  CacheSaveResult SaveRecords();
  // Consume the worker result after joining or acquiring its idle state.
  void ApplyAutosaveResult();
  void JoinAutosave();

  // The description of `key`'s pipeline with the given shaders and layout;
  // false (the results say why) when a shader cannot be had.
  bool BuildDesc(const PipelineKey& key, const ShaderStore::Entry* vs,
                 const ShaderStore::Entry* ps, const StoredLayout& layout,
                 plume::RenderGraphicsPipelineDesc& desc, ShaderStore::ShaderResult* vs_result,
                 ShaderStore::ShaderResult* ps_result);
  // The persistent key of a session key with the layout `stored`.
  PipelineKey PersistentKey(const PipelineKey& key, uint32_t stored) const;
  // Counts a pipeline that could not be made and reports it: the first few, but every key with a fallback (`fallback`: Deferral::has_fallback), once, since the
  // key is remembered as failed and never built again. Every path that ends a build with no pipeline goes through here (the render thread's, a background
  // request's, a precache entry's), so the books and the log agree.
  void LogFailure(const PipelineKey& key, ShaderStore::ShaderResult vs_result,
                  ShaderStore::ShaderResult ps_result, bool fallback);
  // `setup_threads` != 0: the command line prebuild (PrecacheForSetup): that many workers, none
  // leaves, normal priority, no boot mode.
  void StartPrecache(uint32_t setup_threads = 0);
  void StopPrecache();
  void FinishSession();
  // The paths of the cache files and the starter list, and the records they hold (StartPersistence
  // and PrecacheForSetup).
  void LoadPersistent();
  uint64_t HashRecords() const;
  // StartPersistence and PrecacheForSetup: fills setup_copies_ (see SetupOptions::level_samples).
  void MakeStartupCopies(const std::vector<uint32_t>& samples);
  void PrecacheWorker(uint32_t index);

  // How a lookup that gave no pipeline ended: nothing is known of the key
  // (kNone); a build is under way and the draw may wait (kPending); the caller
  // makes it now, already counted (kMakeHere); a precached entry failed in
  // the background (kFailed: made again, and reported, on the caller's path); a
  // request failed in the background and was reported (kReported).
  enum class Take : uint8_t { kNone, kPending, kMakeHere, kFailed, kReported };
  struct PendingTrace {
    // Worker timestamps are published independently of the render thread's draw observations.
    std::atomic<uint64_t> started_us{0}, ready_us{0};
    uint64_t asked_us = 0, first_frame = 0, last_frame = 0, lookup_frames = 0;
    bool logged = false;
  };
  struct TraceContinuation {
    PendingTrace* trace = nullptr;
    std::shared_ptr<void> owner;
    PipelineKey key;
    std::optional<PipelineKey> list_source;
    const char* source = "render";
  };
  struct Miss {
    const Deferral* deferral = nullptr;  // null: the draw may not be skipped
    Take take = Take::kNone;
    // The draw could have been left out but a capture is running (sync_builds.h): the lookup is
    // waited out and counted (MaySkip sets it, Resolve counts it).
    bool held = false;
    bool ready_fallback = false;
    sync_build_log::Background background = sync_build_log::Background::kRequired;
    std::unique_ptr<TraceContinuation> trace;

    bool HasFallback() const { return ready_fallback || (deferral && deferral->has_fallback); }
  };
  // Whether the draw that missed may be left out for now: the deferral's rule, and no capture
  // running (a draw the rule would leave out is `miss.held` then).
  bool MaySkip(Miss& miss);
  plume::RenderPipeline* FindReadyFallback(const Deferral* deferral) const;
  void NoteReadyFallback(const PipelineKey& key, ReadyFallback& fallback, bool pending);
  void LogAndClearDrawUses();
  // A ready precached pipeline for `key` (moved into pipelines_), or null: none,
  // being made while the draw may wait, being claimed now for the render thread
  // to make, or failed (`miss.take` says which).
  plume::RenderPipeline* TakePrecached(const PipelineKey& key, Miss& miss,
                                       const PipelineInputs& inputs);
  // Get's slow path: the key is in neither map. Times a lookup the capture flag held (ResolveMiss).
  plume::RenderPipeline* Resolve(const PipelineKey& key, const PipelineInputs& inputs,
                                 const Deferral* deferral, bool* pending);
  plume::RenderPipeline* ResolveMiss(const PipelineKey& key, const PipelineInputs& inputs, Miss& miss,
                                     bool* pending);
  // Counts a held lookup's wait (sync_builds.h) and logs the first few.
  void NoteSyncWait(const PipelineKey& key, sync_builds::Kind kind,
                    std::chrono::steady_clock::time_point began);
  // The render thread's own builds and its waits for a builder thread, counted for the session and
  // logged (sync_build_log.h): "[pipeline] sync build #N ..." / "sync wait #N ...", the first ones each
  // and then every 16th, and the totals once at Shutdown. `source`: "list" or "request".
  void LogSyncBuild(const PipelineKey& key, const Miss& miss, uint64_t ns);
  void LogSyncWait(const PipelineKey& key, const char* source, uint64_t ns);
  // Remembers a pipeline just had for a draw whose targets take the MSAA level (PrebuildForLevel).
  void NoteLevelDependent(const PipelineKey& key, const PipelineInputs& inputs);
  // The precache entry or the level seed of a persistent key, if there is one.
  struct Precached;
  Precached* FindListed(const PipelineKey& persistent) const;

  Device* device_ = nullptr;
  const GuestLayout* layout_ = nullptr;
  ShaderStore* shaders_ = nullptr;
  std::unordered_map<PipelineKey, std::unique_ptr<plume::RenderPipeline>, PipelineKeyHash>
      pipelines_;
  KeyResult BuildKeyUncached(const XenosState& state, const PipelineInputs& inputs,
                             plume::RenderPrimitiveTopology topology, bool polygonal,
                             const plume::RenderFormat (&color_formats)[kColorTargetCount],
                             plume::RenderFormat depth_format, PipelineKey& key, DepthBias& bias,
                             std::optional<uint32_t> wanted_features);
  struct BuiltKey {
    PipelineKey key;
    DepthBias bias;
  };
  bool draw_memo_enabled_ = false;
  DrawMemoProfile draw_memo_profile_;
  TwoWayDrawMemo<PipelineBuildSignature, BuiltKey> build_key_memo_;
  TwoWayDrawMemo<PipelineKey, plume::RenderPipeline*> pipeline_lookup_memo_;
  // Where kD24S8 is kept as D32 float (format::Depth24Unsupported): the shift that turns
  // the guest's constant offset in 2^-24 steps into the float buffer's steps; 0 otherwise.
  uint32_t depth24_bias_shift_ = 0;
  Stats stats_;
  sync_build_log::Counters sync_log_;  // the session's, render thread only; Stats above restarts every report
  std::unordered_map<PipelineKey, sync_build_log::DrawUse, PipelineKeyHash> skipped_draws_;
  std::unordered_map<PipelineKey, sync_build_log::DrawUse, PipelineKeyHash> pending_ui_fallbacks_;
  std::unordered_map<PipelineKey, sync_build_log::DrawUse, PipelineKeyHash> failed_ui_fallbacks_;
  std::optional<uint64_t> ui_fallback_frame_;
  uint32_t reported_kinds_ = 0;
  bool dynamic_depth_bias_ = false;

  // Persistence: this API's file and the other API's (read too,
  //), the layouts and records they hold plus the session's new
  // ones, the persistent keys recorded, how many records came from the files
  // and how many from this API's own.
  // persist_ is atomic because StartPersistence sets it (last) on the thread that attaches the
  // pack while the render thread may already be running idle ticks.
  std::atomic<bool> persist_{false};
  bool persistence_started_ = false;  // StartPersistence ran (main thread)
  std::filesystem::path cache_path_;  // <exe>/cache/mcla_gpu_pipelines_<api>.bin
  std::filesystem::path other_cache_path_;
  std::filesystem::path starter_path_;  // <exe>/assets/mcla_pipelines.bin
  std::deque<std::string> names_;
  std::vector<std::unique_ptr<StoredLayout>> stored_layouts_;
  std::unordered_map<uint64_t, uint32_t> stored_layout_index_;  // hash -> stored_layouts_
  std::unordered_map<uint32_t, uint32_t> session_layouts_;      // InputLayout::id -> stored
  std::vector<Record> records_;
  std::unordered_set<PipelineKey, PipelineKeyHash> recorded_;
  std::unordered_map<PipelineKey, uint64_t, PipelineKeyHash> warm_costs_;
  uint64_t warm_order_generation_ = 0;
  size_t loaded_records_ = 0;
  size_t own_file_records_ = 0;
  CacheGeneration saved_cache_;  // the last successfully published guest snapshot
  std::chrono::steady_clock::time_point last_save_attempt_;
  std::optional<CacheGeneration> autosave_written_;
  std::thread autosave_thread_;
  std::atomic<PipelineAutosave> autosave_{PipelineAutosave::kIdle};
  bool vulkan_cache_after_precache_ = false;  // startup snapshot scheduled by the render thread
  static constexpr uint32_t kNoLayout = 0xFFFFFFFFu;  // a layout that cannot be persisted

  // Precache: one entry per loaded record, its state moved by
  // compare-exchange (queued -> building or claimed; building -> ready or
  // failed, under precache_mutex_ for the waiter).
  enum PrecacheState : uint8_t { kQueued, kBuilding, kReady, kFailed, kClaimed };
  struct Precached : std::enable_shared_from_this<Precached> {
    PipelineKey key;                  // persistent
    std::unique_ptr<PipelineKey> trace_source;  // startup copy's original list key, when tracing
    const StoredLayout* layout = nullptr;
    std::unique_ptr<plume::RenderPipeline> pipeline;
    std::atomic<uint8_t> state{kQueued};
    uint32_t index = 0;               // its place in precached_
    PipelineKey taken_as;             // the session key it went to (claimed or taken)
    // The worker that began the build (its index in workers_; -1 until it says): the render thread hands it
    // normal priority when a draw is waiting for it (WaitForBuild, pipeline_wait.h). Written by the worker
    // right after the state moved to building.
    std::atomic<int32_t> builder{-1};
    // Why a failed build failed (written with the state, under precache_mutex_): a draw with a fallback key does not make it again, it reports this.
    ShaderStore::ShaderResult vs_result = ShaderStore::ShaderResult::kOk;
    ShaderStore::ShaderResult ps_result = ShaderStore::ShaderResult::kOk;
    bool taken = false;
    // Render thread only: a draw that may be skipped asked for it, in this frame
    // (EndFrame's count); the worker is told to make it first.
    bool asked = false;
    bool visible_raised = false;  // render thread: its in-progress builder was raised
    uint64_t asked_frame = 0;
    PendingTrace trace;
    // A level seed (SeedForLevel): owned by seeds_by_key_ and shared with the queues and the worker
    // building it, outside the list's numbers (no index, no claim of the start, no count of the list's
    // end). `seed_gen` is the run it belongs to (level_seeds::SeedBook).
    bool seed = false;
    uint32_t seed_gen = 0;
  };
  std::vector<std::unique_ptr<Precached>> precached_;
  // Session keys served by another key's pipeline (same persistent key).
  std::unordered_map<PipelineKey, plume::RenderPipeline*, PipelineKeyHash> aliases_;
  std::unordered_map<PipelineKey, Precached*, PipelineKeyHash> precached_by_key_;
  std::vector<std::thread> workers_;
  // The render thread's wait for a build a worker has begun (pipeline_wait.h). workers_ is reserved before
  // the first worker starts, so the ones counted by workers_started_ (released after each start) can be
  // read from the render thread while the others are still being added. worker_raised_[i]: the render
  // thread gave worker i normal priority for a draw that waited; the worker goes back to its own level
  // when it takes its next entry.
  std::atomic<uint32_t> workers_started_{0};
  std::unique_ptr<std::atomic<bool>[]> worker_raised_;
  uint32_t handovers_ = 0;      // waits that raised a worker (render thread)
  uint32_t made_here_too_ = 0;  // waits that ended with the render thread making the pipeline itself
  // Waits for `state` to leave "building" (precache_mutex_ is taken inside). True: it did. False: the wait
  // gave up for the render thread to make the pipeline itself (pipeline_wait.h; never when
  // `may_make_here` is false). `*raised`: a worker was handed normal priority in this wait. Render thread.
  bool WaitForBuild(const std::atomic<uint8_t>& state, const std::atomic<int32_t>& builder,
                    bool may_make_here, bool* raised);
  void RaiseWorker(int32_t index);
  void RaiseVisibleBuilder(const std::atomic<uint8_t>& state, const std::atomic<int32_t>& builder,
                           bool& raised);
  // Counts a wait that raised a worker or ended with the render thread making the pipeline too, and
  // writes the first few as a line ("[pipeline] sync wait handover ...").
  void NoteHandover(const PipelineKey& key, const char* source, bool raised, bool made_here,
                    uint64_t waited_ns);
  // Where the workers are in the queue (work_mutex_, precache_queue.h): the cursor, and the windows
  // the render thread's claims in boot mode put in front of it (FollowRenderThread). No claim moves the
  // cursor, so no entry is left behind.
  precache_queue::Cursor list_;
  std::atomic<bool> stop_precache_{false};
  std::atomic<uint32_t> precache_ready_{0};
  std::atomic<uint32_t> precache_failed_{0};
  std::atomic<uint32_t> precache_finished_{0};  // entries built by a worker or claimed here
  std::chrono::steady_clock::time_point precache_start_;
  std::mutex precache_mutex_;
  std::condition_variable precache_done_;

  // Boot mode (fewer than kBootBoostBelow usable processors, a list to make): on a first start
  // the title's first frame asks for hundreds of the list's pipelines at once, and two workers
  // at below normal priority, sharing four processors with the guest's own threads, made them
  // slower than the guest asked. Until the list is done or kBootSeconds have passed, up to all
  // the processors but one make pipelines at normal priority, and a claim by the render thread
  // has the workers make the entries after it first (FollowRenderThread). Then the extra workers
  // leave and the others drop to background priority, as with more processors, which never have it.
  std::atomic<bool> boot_mode_{false};
  // The command line prebuild: set before the workers start, not changed while they run. Its
  // workers run at normal priority and drop each pipeline once it is made.
  bool setup_mode_ = false;
  // The copies of records for startup shader variants and sample counts, in the order of the records
  // they were made from; setup_copy_source_[i] is the index in records_ of setup_copies_[i]'s
  // record. StartPrecache puts each right after its record; a draw takes one like a record, and
  // it is recorded only then (TakePrecached). Both are set before the workers start.
  std::vector<Record> setup_copies_;
  std::vector<uint32_t> setup_copy_source_;
  // The counts MakeStartupCopies was given (what this start draws the images of the screen at,
  // StartSampleCounts); StartPrecache orders the queue by them. Set before the workers start.
  std::vector<uint32_t> start_samples_;
  uint32_t steady_workers_ = 0;           // the workers that stay: indices below it
  // The entries the render thread made itself, in any mode (NoteClaim): how many, which entries
  // of the queue (first and last) and when (microseconds after the start; -1 for none). Written
  // by the render thread, read once by whichever thread logs "precache done".
  std::atomic<uint32_t> precache_claims_{0};
  std::atomic<uint32_t> precache_first_claim_index_{0};
  std::atomic<uint32_t> precache_last_claim_index_{0};
  std::atomic<int64_t> precache_first_claim_us_{-1};
  std::atomic<int64_t> precache_last_claim_us_{-1};
  std::chrono::steady_clock::time_point boot_deadline_;
  std::atomic<uint32_t> boot_claims_{0};  // entries the render thread made itself in boot mode
  std::atomic<uint32_t> boot_waits_{0};   // ... and builds under way it waited for
  void EndBootMode(const char* why);
  // The render thread made entry `index` itself in boot mode: the workers make the entries after it
  // first (a window, precache_queue.h), then go on where they were.
  void FollowRenderThread(size_t index);
  void NoteClaim(size_t index);
  bool HasListWork() const;                // work_mutex_ held
  bool NextListEntry(size_t& index);       // work_mutex_ held

  // Background builds for keys no record names. A request holds what the
  // worker reads -- the shaders (the pack's, which live as long as the store),
  // and the layout through stored_layouts_ -- and its state moves like an
  // entry's (queued -> building -> ready or failed, under precache_mutex_;
  // claimed: the render thread made it). The map and the requests' lifetime are
  // the render thread's; a request still queued when taken is kept alive by the
  // queue until a worker finds it claimed.
  struct Request {
    PipelineKey key;                        // the session key
    const ShaderStore::Entry* vs = nullptr;
    const ShaderStore::Entry* ps = nullptr;  // null: depth only
    const StoredLayout* layout = nullptr;    // owned by stored_layouts_
    uint32_t stored = 0;                     // its index there
    uint64_t asked_frame = 0;
    PendingTrace trace;
    bool fallback = false;                  // the asking draw has a fallback key (Deferral::has_fallback)
    // A copy for a coming MSAA level (PrebuildForLevel), in low_ until a draw asks for it (then
    // `promoted`: it was moved up to urgent_). Render thread only.
    bool low = false;
    bool promoted = false;
    bool visible_raised = false;
    std::atomic<uint8_t> state{kQueued};
    std::atomic<int32_t> builder{-1};       // the worker that began it (Precached::builder)
    std::unique_ptr<plume::RenderPipeline> pipeline;
    ShaderStore::ShaderResult vs_result = ShaderStore::ShaderResult::kOk;
    ShaderStore::ShaderResult ps_result = ShaderStore::ShaderResult::kOk;
  };
  // Work a worker takes before the rest of the precache list: a request, or
  // an entry of the list a draw is waiting for.
  struct Urgent {
    Precached* precached = nullptr;
    std::shared_ptr<Request> request;
    std::shared_ptr<Precached> seed;  // a level seed: the queue and the worker keep it alive
  };
  std::unordered_map<PipelineKey, std::shared_ptr<Request>, PipelineKeyHash> requests_;
  std::deque<Urgent> urgent_;  // work_mutex_
  // After urgent_, before the precache list: the copies for a coming MSAA level (work_mutex_).
  std::deque<Urgent> low_;
  // The pipelines drawn into targets that take the MSAA level, apart from their sample count: the
  // session key with sample_count = the draw's guest samples (2 or 4), and the stored layout.
  struct LevelDependent {
    PipelineKey key;
    uint32_t stored = 0;
  };
  std::vector<LevelDependent> level_dependent_;
  std::unordered_set<PipelineKey, PipelineKeyHash> level_dependent_index_;
  // The copies PrebuildForLevel waits for.
  std::vector<std::shared_ptr<Request>> prebuild_requests_;
  std::vector<Precached*> prebuild_precached_;
  std::vector<std::shared_ptr<Precached>> prebuild_seeds_;  // seeds a drawn pipeline's copy turned out to be
  // Level seeds. seed_ is after urgent_, low_ and the list (work_mutex_); seed_active_ the seeds being
  // built from it and seed_slots_ the most at once (level_seeds::Slots). The rest is the render thread's:
  // the seeds by persistent key (taken ones stay, as the alias marker of a precache entry), the level
  // they are for (0: none), the generation of the run and the frame of the next look at the budget.
  std::deque<Urgent> seed_;
  uint32_t seed_active_ = 0;
  uint32_t seed_slots_ = 1;
  std::unordered_map<PipelineKey, std::shared_ptr<Precached>, PipelineKeyHash> seeds_by_key_;
  // Made seeds that were let go, destroyed level_seeds::kReleasePerFrame a frame (EndFrame). No command
  // list ever held them.
  std::vector<std::unique_ptr<plume::RenderPipeline>> seed_graveyard_;
  uint32_t seed_level_ = 0;
  uint32_t seed_gen_ = 0;
  uint64_t seed_next_check_ = 0;
  level_seeds::SeedBook seed_book_;
  std::mutex work_mutex_;
  std::condition_variable work_cv_;
  uint64_t frame_ = 0;  // EndFrame's count, for the waits
  bool trace_pending_ = false;
  uint64_t trace_base_frame_ = 0;
  std::vector<uint64_t> trace_frame_starts_;
  void TraceLookup(PendingTrace& trace);
  void TraceResult(const PipelineKey& key, PendingTrace& trace, const char* source,
                   const PipelineKey* list_source = nullptr);
  void TraceRenderResult(TraceContinuation& continuation, uint64_t start_us, uint64_t ready_us);

  // PrebuildForLevel's second half: the seeds (see the top of the file). `covered`: the persistent keys at
  // `level` that the first half dealt with.
  void SeedForLevel(uint32_t level, uint32_t from_level,
                    const std::unordered_set<PipelineKey, PipelineKeyHash>& covered,
                    LevelPrebuild& result);
  // The untaken seeds go (queued ones are cancelled, made ones freed) and the run is reported.
  void DropSeeds(const char* why);
  // Once a frame (EndFrame): the run's line when it is done, the look at the video memory.
  void SeedFrame();
  bool HasSeedWork() const;  // work_mutex_ held

  void PushUrgent(Urgent urgent);
  // Hands `key` to the builders. False when it cannot be built in the
  // background (no shaders, a layout that cannot be stored, no workers).
  // `fallback`: the draw has a fallback key (Deferral::has_fallback): a failure is logged for the key.
  bool StartRequest(const PipelineKey& key, const PipelineInputs& inputs, bool fallback);
  // The background build of `key`, if one was asked for: taken when ready,
  // waited for when the draw may not be skipped (made here when no worker had
  // begun it), pending when it may.
  plume::RenderPipeline* TakeRequested(const PipelineKey& key, Miss& miss);
  // A finished request into pipelines_ (null for a failure, reported) and the
  // records.
  plume::RenderPipeline* AdoptRequest(const PipelineKey& key, Request& request);
  void TakeFinishedRequests();
  void NotePendingTaken(uint64_t asked_frame);
  void NotePrecacheEntryDone();
  void BuildPrecached(Precached& entry);
  void BuildRequest(Request& request);
};

}  // namespace mcla::gpu
