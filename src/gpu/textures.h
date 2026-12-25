#pragma once
// ===========================================================================
// MCLA GPU renderer -- guest textures on the host
// ===========================================================================
// Every texture fetch
// constant a draw's shaders read becomes a bindless slot (bit 31 = PWL gamma
// on read, shader_common.h): from a resolve product when the guest rendered
// that texture (resolve.h), or from a host texture decoded from guest memory.
//
// Identity (TextureKey): the fetch constant after the SDK's own cleanup
// (texture_util::GetSubresourcesFromFetchConstant: the base or the mips
// dropped when absent, the mip range clamped to the size), with the base and
// mip addresses physical -- texture headers carry the 0xE0000000 window,
// the device's fetch constants physical addresses (memory
// project_mcla_frame_census) -- plus format, endian, tiling, packed mips,
// dimension, size and pitch. The swizzle and the signs are not part of it:
// one host texture serves every swizzle through views (TextureViews), and the
// gamma sign is the index's bit 31.
//
// A host texture has every level the key names (level 0 even when the base
// is absent: the sampler's mip range keeps it unread) in the host format of
// format.h TextureHost, decoded on the CPU (texture_decode.h) into scratch
// memory, copied in one sequential pass into the frame's upload ring (never
// read back: write-combined) and copied to the texture.
//
// Staying exact (as GeometryCache): the guest ranges of an entry (its base
// and its mips) are watched -- armed before the copy -- and a write
// notification makes the next use decode again, into the same texture: the
// list's order keeps earlier draws on the earlier contents. An entry whose
// contents change in kDynamicStreak frames of use in a row, or whose pages
// the watch cannot cover (a read-only page), is hashed instead: every frame
// it is used its guest bytes are hashed and compared; it goes back to the
// watch after kStableStreak unchanged frames, the wait doubling at each
// return. Entries unused for kEvictFrames frames give their memory back.
//
// Lookups: a draw reads ~2 fetch constants, a bench frame ~12000. The Scene
// memoizes what Bind2D returns by the fetch's raw dwords and reuses it while
// two counters are unchanged: epoch() -- every write notification that touches
// an entry, every eviction, and BeginFrame every kRefreshFrames frames (which
// keeps the entries' last use current for the eviction) -- and the product
// generation of the fetch's base page (ProductGeneration), which the resolve
// bridge bumps when a product of that page is activated or deactivated: the
// ~13 product changes a frame then invalidate only their own fetches, not the
// whole memo (measured: a global epoch there dropped the memo from 99% to
// 83%). A binding of a hashed entry, or a failure, is only good for the frame
// it was made in (per_frame): those are compared, or retried, once per frame
// of use. Sync() takes the write notifications; the Scene calls it once per
// draw before the memo.
//
// What is not done (logged once per key, the null texture bound; none of it
// in the measured frames): formats outside format.h's table,
// 1D/3D/cube/stacked textures, a signed sign on a UNORM host format, the
// biased sign, a non-zero exponent adjust.
//
// Decode ahead: the CPU half of an upload (untile, swap, load) is most of what a burst of new
// textures costs the render thread (the game streaming in the next stretch of road: 66-280
// textures, 2.5-7 MB in one frame). The Renderer looks at the draws already queued behind the
// one it executes (Renderer::PrefetchTextures); Prefetch makes the entry of a texture such a draw
// reads for the first time, arms its pages and hands the decode of all its levels to the
// DecodePool (texture_decode_pool.h). The draw's own Bind2D then finds the entry and Upload takes
// the decoded levels (waiting for a worker that is on them, or decoding itself when none started):
// the render thread only copies them into the upload ring and records the copies. The decode is
// the same function on the same guest bytes, and the watch keeps it exact the same way: the pages
// are armed before the first byte is read, the entry's version is noted, and Upload uses the
// result only while the version is still that one (a write notification since then makes it
// decode in place again, as for any write). The guest may reuse memory once the render thread
// publishes a fence, so jobs of earlier records are settled before one is (QuiesceDecodes).
//
// The look is 50 ns or so a draw (the shaders' fetch masks, the fetch constants out of the record,
// a hash and a probe each) and finds nothing new in almost every frame: with it always on the
// render thread spent 0.1-0.25 ms more per frame at 3800 draws (frame log: pool on against off).
// So it only runs in a burst: when NoteCreated sees kBurstCreations new textures at most
// kBurstGapDraws executed draws apart, and until kPrefetchHotDraws draws after the last of them
// (prefetching()). One or two new textures a frame, the usual trickle, decode in place as before:
// tens of microseconds each.
// CHECK: the 50 ns and the 0.1-0.25 ms are read from the frame logs (render thread cpu_ms of runs
// with the pool on and off, the faster decode taken off), not from a profile of the look itself;
// the textures line's "lookahead on for ... draws/frame" is the figure to read after a run: the
// burst test should keep it to a few tens, and cpu_ms with the pool on should be the pool-off
// one's again.
//
// Threading: render thread only, after Initialize. (The pool's workers only decode: they read the
// guest bytes and the plan a job carries, and write the job's own buffer.)
// ===========================================================================

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <plume_render_interface.h>

#include "descriptors.h"
#include "format.h"
#include "guest_memory.h"
#include "key_guard.h"
#include "puddle_mask_rules.h"
#include "region_index.h"
#include "scale.h"
#include "texture_bytes.h"
#include "texture_decode.h"
#include "texture_decode_pool.h"
#include "texture_mods.h"

namespace mcla::gpu {

class Device;
class FrameRing;
class ResolveCache;
class ResolveMemory;
class UploadRing;
class PrefetchedTexture;  // textures.cpp: a texture's levels decoded ahead by the pool

// One level of a texture upload: where its blocks are read from (a decode request whose source
// points into guest memory) and how the decoded rows lie in the upload memory.
struct TextureLevelPlan {
  uint32_t level = 0;
  uint32_t address = 0;              // the level's storage origin in guest memory (for messages)
  texture_decode::Request request;   // source.data / readable set
  uint32_t pitch = 0;                // host row pitch in the upload memory (aligned)
  uint32_t rows = 0;
  uint64_t size = 0;                 // pitch * rows
  uint64_t offset = 0;               // in a prefetch's buffer
};

// The identity of a guest texture's contents.
struct TextureKey {
  uint32_t base_page = 0;  // physical address >> 12; 0 = no base level
  uint32_t mip_page = 0;   // physical address >> 12; 0 = no mips
  uint16_t width = 0;      // texels
  uint16_t height = 0;
  uint16_t depth = 0;      // 1 for 2D; layers or slices otherwise
  uint16_t pitch = 0;      // base row pitch in texels / 32 (fetch dword 0)
  uint8_t format = 0;      // xenos::TextureFormat
  uint8_t endian = 0;
  uint8_t mip_max_level = 0;
  uint8_t dimension = 0;   // xenos::DataDimension
  uint8_t tiled = 0;
  uint8_t packed_mips = 0;
  uint8_t stacked = 0;
  uint8_t reserved = 0;

  bool operator==(const TextureKey& o) const;
  bool operator!=(const TextureKey& o) const { return !(*this == o); }
  uint32_t levels() const { return uint32_t(mip_max_level) + 1; }
  // "k_DXT1 512x256 tiled @06e65000 mips @06f65000 0-9", for the logs.
  std::string Describe() const;
};
static_assert(sizeof(TextureKey) == 24);
// Hashed (TextureKeyHash: XXH3 over the object) and compared (==: memcmp) as bytes: no padding, every member set (key_guard.h).
static_assert(key_guard::kNoPadding<TextureKey>, "TextureKey is hashed and compared as bytes: it must have no padding (key_guard.h)");
static_assert(key_guard::AllMembersSet<TextureKey>(), "every TextureKey member needs a default initializer (key_guard.h)");

struct TextureKeyHash {
  size_t operator()(const TextureKey& key) const;
};

// The guest memory a 2D texture's contents occupy, from the SDK's layout:
// [0] the base level, [1] the mips (address, bytes; bytes 0 when absent).
void TextureGuestRanges(const TextureKey& key, uint32_t ranges[2][2]);

// Where level `level` of a 2D `key` lives in guest memory and how its blocks
// are laid out there -- what TextureCache::Upload reads, and what a resolve or
// a write-back writes: the physical origin of the level's
// storage (base, mip or packed tail), the bytes the storage spans from it, and
// the decode request (pitch, block size, tiling, endian, tail offset, size in
// blocks; `decompress` kNone, `data`/`readable` unset). False when the level
// has no storage (no base for level 0, no mips above it) or the SDK has no
// block size for the format.
struct TextureLevelStorage {
  uint32_t address = 0;
  uint64_t extent = 0;
  texture_decode::Request request;
};
bool GetTextureLevelStorage(const TextureKey& key, uint32_t level, TextureLevelStorage* out);

// A texture fetch constant read for binding.
struct TextureFetch {
  bool is_texture = false;  // fetch constant type kTexture
  TextureKey key;
  uint16_t swizzle = 0;     // the fetch's 12-bit swizzle
  uint8_t signs[4] = {};    // xenos::TextureSign per component
  uint32_t mip_min = 0;     // as GetSubresourcesFromFetchConstant leaves them
  uint32_t mip_max = 0;
  int32_t exp_adjust = 0;
  bool gamma = false;       // signs x, y, z all kGamma (shader_common.h bit 31)
  // The fetch's own base page (physical), before the SDK's cleanup drops it
  // from the key when the mip range starts above level 0: the image the
  // guest made, which a resolve product of it is keyed by.
  uint32_t image_base_page = 0;
};
// `dwords`: the six host-order dwords of the fetch constant, from the device
// (physical addresses) or from a texture header (windowed): both normalize.
TextureFetch ReadTextureFetch(const uint32_t dwords[6]);

// The host swizzle a view needs: the fetch constant's swizzle over the host
// format's (Xenia TextureCache::GuestToHostSwizzle, SDK pipeline/texture/
// cache.cpp, BSD-3-Clause): a guest component >= 4 is a constant (6 and 7
// folded to 0 and 1), otherwise it reads the host component the host
// format's swizzle names.
uint16_t GuestToHostSwizzle(uint16_t fetch_swizzle, uint16_t host_format_swizzle);

// The views of one host texture, one per (host swizzle, mip count), each in
// its own bindless slot -- shared by memory textures and resolve products (a
// fetch may read a product's first levels only, resolve.h).
class TextureViews {
 public:
  TextureViews() = default;
  TextureViews(const TextureViews&) = delete;
  TextureViews& operator=(const TextureViews&) = delete;

  // The slot of `texture` (2D, its first `levels` mips, `format`) seen with
  // `host_swizzle`, created on first use. kInvalidBindlessSlot on failure
  // (logged by the caller).
  uint32_t Slot(Device& device, BindlessHeap& heap, const plume::RenderTexture& texture,
                plume::RenderFormat format, uint32_t levels, uint16_t host_swizzle,
                const char* name);
  // Hands every slot back to the heap (deferred by the FrameRing) and retires
  // the views. The texture they name must be retired after this.
  void Release(FrameRing& frames, BindlessHeap& heap);
  // GPU idle, heap about to go: drops the views without touching the heap.
  void Drop() { views_.clear(); }
  size_t size() const { return views_.size(); }

 private:
  struct View {
    uint16_t host_swizzle = 0;
    uint32_t levels = 0;
    std::unique_ptr<plume::RenderTextureView> view;
    uint32_t slot = kInvalidBindlessSlot;
  };
  std::vector<View> views_;
};

class TextureCache {
 public:
  static constexpr uint32_t kDynamicStreak = 3;
  static constexpr uint32_t kStableStreak = 60;
  static constexpr uint32_t kMaxStableStreak = 7680;
  static constexpr uint64_t kEvictFrames = 600;
  static constexpr uint64_t kRefreshFrames = 60;

  // Textures made from the game's memory since the start, by the format the host holds them in,
  // and the mip levels an upload left unwritten (the game has no memory for them).
  struct Made {
    uint32_t bc1 = 0, bc2 = 0, bc3 = 0, other_block = 0, decompressed = 0, uncompressed = 0;
    uint64_t unwritten_levels = 0;
  };
  const Made& made() const { return made_; }

  struct Binding {
    uint32_t slot = kNullTexture2DSlot;  // with kTextureGammaBit when asked
    bool per_frame = false;              // good for this frame only
    bool from_product = false;           // a resolve product, not guest memory
    // Host texels per guest texel of what is bound: a resolve product's scale
    //, 1 for everything made from guest memory. A reader in
    // texel units (the present) multiplies the guest size by it.
    Scale scale;
    // With `from_product`: the product's own scale (`scale` is smaller when
    // the reader gets a reduced copy) and whether a depth source made it.
    Scale product_scale = Scale::None();
    bool depth_source = false;
    bool linear_filter = false;          // enhanced planar road reflection
    // The binding recorded a pass of its own (a decode from the resolve
    // memory): the list has no framebuffer and another pipeline state, and the
    // caller binds its own again.
    bool list_state_changed = false;
    // A texture mod's replacement is bound (texture_mods.h): its own size and
    // mip chain. The sampler's mip range moves by `lod_shift` (log2 of the
    // replacement's width over the guest's) and stays below `levels`.
    bool replaced = false;
    int32_t lod_shift = 0;
    uint32_t levels = 0;
  };

  TextureCache() = default;
  ~TextureCache();
  TextureCache(const TextureCache&) = delete;
  TextureCache& operator=(const TextureCache&) = delete;

  void Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, UploadRing& upload,
                  GuestMemory& memory, ResolveCache& resolve, ResolveMemory& resolve_memory);
  // GPU idle, FrameRing drained, before the BindlessHeap shuts down.
  void Shutdown();
  void StopDecodeWorkers() { pool_.Stop(); }

  void BeginFrame(uint32_t slot);

  // The bindless slot (kTextureGammaBit when the fetch asks for the PWL gamma)
  // of the 2D texture `fetch` names, its decode and upload recorded into
  // `list` when needed. The null 2D slot when it cannot be had (counted, the
  // reason logged once per key). `reader_scale`: the resolution scale of the
  // reading draw's targets -- a resolve product made at a larger one is read
  // through its copy reduced to the reader's density (ResolveCache::
  // ReducedSlot), as the console reads it; Scale::None() binds the product as
  // it is (the present, which samples it by its own size).
  Binding Bind2D(const TextureFetch& fetch, Scale reader_scale,
                 plume::RenderCommandList* list);

  // The slot (kTextureGammaBit when the fetch asks) of the 2D texture `fetch` names IF it exists now, for a reader that does not draw: the ray traced car passes bind the
  // textures of cars beside the player, some of which no draw names in this frame. A resolve product of the image (read as it is: no reduced copy, no recorded pass), or a
  // texture decoded from guest memory that was uploaded and has no write pending, in a host texture of the cache. Nothing is created, decoded or uploaded and nothing is
  // logged; the entry is marked used in this frame (the budget's Trim and the idle eviction leave it). kNullTexture2DSlot when there is nothing to hand out: a texture the
  // cache never made or gave back, a replacement or a depth product it would not bind here, a dimension other than 2D. Render thread.
  // CHECK: a resolve product is handed out in whatever layout the last draw that read it left it in (a compute pass reads it at the history trigger); a product that was written
  // later in the frame than its last read would need a barrier this call cannot record. The first run's validation layer says.
  uint32_t Peek2D(const TextureFetch& fetch);

  // The image that stands for a scene colour product for the rest of a frame (the temporal
  // upscaler's output, temporal.h): every fetch whose resolve product (ResolveCache::Find) is
  // `product` (or `other_product`) binds `texture` instead, through its own swizzle's view, as a
  // per-frame binding. The fetches memoized with the products are bound again (the pages' product
  // generation moves at each set and at the clear). `texture` stays alive and in SHADER_READ while
  // it is set. Render thread.
  struct Override {
    const void* product = nullptr;  // the ResolveCache::Product replaced (compared, never read)
    uint32_t page = 0;              // its base page, where the memoized fetches are bumped
    // A second product the same image stands in for (null: none). The game draws the scene into
    // one of a pair of products and alternates them every frame; the reads before the anchor are
    // given the stand-in whichever of the pair the frame uses (temporal.h, StandInForPostChain).
    const void* other_product = nullptr;
    uint32_t other_page = 0;
    const plume::RenderTexture* texture = nullptr;
    plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
    Scale scale;  // host texels per guest texel of `texture`
    bool Replaces(const void* candidate) const {
      return candidate && (candidate == product || candidate == other_product);
    }
  };
  void SetOverride(const Override& override);
  void ClearOverride();
  bool has_override() const { return override_active_; }
  // The views of the override's texture go (retired behind the frames that name them): before the
  // texture is released.
  void ReleaseOverrideViews();
  // At shutdown (GPU idle, the heap going): the views go at once, their slots are not handed back.
  void DropOverrideViews() { override_views_.Drop(); }
  // How many fetches the override has bound so far (counted in Bind2D: a fetch the Scene memoizes
  // after its first bind in a frame counts once, not per draw). The difference between two moments
  // of a frame is what the override served between them.
  uint64_t override_binds() const { return override_binds_; }

  // Takes the write notifications of textures and resolve products.
  void Sync();
  uint64_t epoch() const { return epoch_; }

  // The content hash of the base level of the 2D texture `key`: XXH3-64 of its guest storage, the number the texture dumps (`<name>__<hash>.dds`) and the texture mods name a texture
  // by. Taken once per texture and again when the guest writes it (the entry's version), only for a texture the cache holds (the draws that read it have bound it) and watches (a
  // texture that is hashed every frame, a render target's contents, has none). 0 when the cache has no such entry yet (the texture's first draw is being prepared), no base level, or
  // the memory cannot be read. Render thread. The G-buffer's per-texture materials (gbuffer_materials.h) key unnamed textures, most of the city's, by it.
  uint64_t ContentHashOf(const TextureKey& key);
  // Inspect the bound texture's sampled mip levels for a whole-surface puddle.
  bool PuddleMask(const TextureFetch& fetch);
  void NotePuddleFallback(puddle_mask::Fallback reason) { puddle_mask::CountFallback(stats_.puddle_fallback, reason); }
  void NotePuddleDraw(uint64_t ns) { ++stats_.puddle_draws; stats_.puddle_draw_ns += ns; }
  // Every memoized binding goes.
  void BumpEpoch() { ++epoch_; }

  // The generation of the products at physical page `page` (a bucket of
  // pages): bumped by the resolve bridge whenever a product whose base is
  // there is activated or deactivated, which changes what fetches of that
  // page bind.
  static constexpr uint32_t kGenerationBuckets = 4096;
  static uint32_t GenerationBucket(uint32_t page) {
    return (page * 2654435761u) >> (32 - 12);
  }
  uint32_t ProductGeneration(uint32_t page) const {
    return product_generations_[GenerationBucket(page)];
  }
  void BumpProductGeneration(uint32_t page) { ++product_generations_[GenerationBucket(page)]; }

  // Texture dumps (texture_mods.h): every texture bound in the next frame is
  // written to <mods>/textures_dump/<dictionary>/<name>__<hash16>.dds, once
  // per hash per session. mcla_gpu_texture_dump does it for every texture
  // uploaded, all the time. Any thread (a key bind).
  void RequestDump() { dump_requested_.store(true, std::memory_order_relaxed); }
  // The same for every texture the cache holds now (the pause menu: the frame
  // under it shows the menu, the world's textures are still held). Any thread.
  void RequestDumpAll() { dump_all_requested_.store(true, std::memory_order_relaxed); }

  // Texture mods: the textures_replace/ folders are indexed again at the start
  // of the next frame and every replacement is read again from its file, so
  // files added, edited or removed while the game runs take effect. Any thread
  // (the pause menu).
  void RequestReload() { reload_requested_.store(true, std::memory_order_relaxed); }

  // Decode ahead (see above). For a draw that has not executed yet, with the stream sequence of
  // its record: the fetch constant (six host-order dwords) it reads. A texture that is new to
  // the cache and read from guest memory gets its entry now and its decode on a worker; anything
  // else (known, a resolve product, a 1D/3D/cube/stacked fetch, texture mods on) is left to
  // Bind2D. Cheap for a fetch seen before.
  void Prefetch(const uint32_t dwords[6], uint64_t sequence);
  // True while the lookahead is on: workers decode ahead (mcla_gpu_texture_decode_threads) and a
  // burst of new textures is on (see above). Off, a draw costs the renderer nothing for it.
  bool prefetching() const { return prefetch_hot_ != 0; }
  // After each draw the renderer executes: the clock the burst test and the countdown run on.
  void DrawExecuted() {
    ++draw_clock_;
    if (prefetch_hot_ != 0) {
      --prefetch_hot_;
      ++stats_.prefetch_draws;
    }
  }
  // Before the render thread publishes the fence with stream sequence `fence`: the decodes of
  // earlier records that have not started are cancelled, those running are waited for, so no
  // worker reads memory the guest may reuse.
  void QuiesceDecodes(uint64_t fence) {
    if (pool_.running()) {
      pool_.Quiesce(fence);
    }
  }

  // One line of statistics since the last call.
  std::string TakeSummary(uint64_t frames);

  // The video memory budget's calls (vram_budget.h); render thread, at the
  // start of a frame. Trim releases the textures nothing bound for
  // `idle_frames` frames (so never one bound in this frame), the longest idle
  // first, until about `bytes` are released or `max_items` textures are; each
  // is decoded from guest memory again when it is bound. The mod replacements
  // nothing holds and nothing bound as long go with them.
  TrimResult Trim(uint64_t idle_frames, uint64_t bytes, uint32_t max_items);
  // Host bytes of the textures and replacements held.
  uint64_t HeldBytes() const;

 private:
  enum class Mode : uint8_t { kWatched, kHashed };
  // A mod's replacement, one per content hash, shared by every entry whose
  // base level hashes to it; uploaded once when first needed.
  struct Replacement {
    std::unique_ptr<plume::RenderTexture> texture;
    plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t levels = 0;
    TextureViews views;
    uint64_t bytes = 0;
    uint64_t last_frame = 0;
  };
  struct Entry {
    TextureKey key;
    format::TextureHostFormat host;
    plume::RenderFormat host_format = plume::RenderFormat::UNKNOWN;
    bool decompressed = false;
    std::unique_ptr<plume::RenderTexture> texture;
    TextureViews views;
    plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
    // Guest storage: [address, address + bytes) for the base and the mips.
    uint32_t ranges[2][2] = {};
    RegionIndex::Id region_ids[2] = {RegionIndex::kNone, RegionIndex::kNone};
    bool watchable = true;
    Mode mode = Mode::kWatched;
    bool armed = false;
    uint64_t version = 1;           // bumped by write notifications
    uint64_t content_hash = 0;      // ContentHashOf: the base level's XXH3-64 as of content_version
    uint64_t content_version = 0;   // the `version` it was taken at (0: not taken)
    puddle_mask::Memo puddle;
    uint64_t uploaded_version = 0;  // 0 = never uploaded
    uint64_t uploaded_hash = 0;     // hashed mode: the guest bytes uploaded
    uint64_t last_frame = 0;
    uint64_t checked_frame = 0;     // hashed mode: frame of the last comparison
    bool changed_in_frame = false;
    uint32_t changed_streak = 0;
    uint32_t stable_streak = 0;
    uint32_t stable_required = kStableStreak;
    uint64_t bytes = 0;             // host bytes, for the statistics
    // The content hash of the base level as last uploaded (0: not computed --
    // no mods and no dumping, or no base); the replacement it selects, null
    // when none: the guest's decode is what the entry holds then.
    uint64_t base_hash = 0;
    Replacement* replacement = nullptr;
    // The levels a worker decodes (or decoded) ahead of the first draw that needs them; taken by
    // the Upload that follows, dropped with the entry or when stale (textures.cpp).
    std::shared_ptr<PrefetchedTexture> prefetch;
  };
  // `known_ranges`: the key's guest ranges when the caller has them (TextureGuestRanges' answer),
  // so the layout is not computed again.
  Entry* Create(const TextureKey& key, const TextureFetch& fetch, std::string* why,
                const uint32_t (*known_ranges)[2] = nullptr);
  // Decodes every level into the frame's ring and records the copies. False:
  // a level could not be read (logged by the caller).
  bool Upload(Entry& entry, plume::RenderCommandList* list, std::string* why);
  uint64_t HashGuest(const Entry& entry);
  // Before a decode: hashes the base level when mods or dumps need it, dumps
  // it when asked, and points the entry at its replacement. True when a
  // replacement holds the texture (no decode then).
  bool SelectReplacement(Entry& entry, plume::RenderCommandList* list);
  // The replacement for `hash`, loaded and uploaded on first use; null when
  // no mod has one or its file was refused (logged once).
  Replacement* ReplacementFor(uint64_t hash, plume::RenderCommandList* list);
  // RequestReload, at the start of a frame.
  void ReloadMods();
  // Writes the entry's base level unless done this session. `hash` is the
  // base level's content hash taken just now; 0 takes it here.
  void DumpEntry(const Entry& entry, uint64_t hash = 0);
  void DrainInvalidations();
  void Destroy(Entry& entry, bool for_shutdown);
  void EvictSome();
  Binding Fail(const TextureKey& key, const char* what, const std::string& detail);

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  UploadRing* upload_ = nullptr;
  GuestMemory* memory_ = nullptr;
  GuestMemory::Subscriber subscriber_ = GuestMemory::kNoSubscriber;
  ResolveCache* resolve_ = nullptr;
  ResolveMemory* resolve_memory_ = nullptr;

  std::unordered_map<TextureKey, std::unique_ptr<Entry>, TextureKeyHash> entries_;
  RegionIndex regions_;
  // By region id: every entry over that exact range (two keys may read the
  // same bytes -- another format or size); a write reaches all of them.
  std::vector<std::vector<Entry*>> region_owners_;
  std::unordered_set<TextureKey, TextureKeyHash> failed_;    // failures, reported once
  std::unordered_set<TextureKey, TextureKeyHash> reported_;  // warnings, reported once
  std::vector<GuestMemory::Range> drained_;
  std::vector<uint8_t> scratch_;
  DecodePool pool_;
  // Fetches Prefetch has looked at in the current epoch (by a hash of the six dwords): a fetch
  // repeats in many draws, and one that was decided on is not decided on again.
  struct SeenFetch {
    uint64_t hash = 0;
    uint64_t epoch = 0;
  };
  static constexpr size_t kSeenFetches = 4096;
  std::array<SeenFetch, kSeenFetches> prefetch_seen_{};
  // Frames a decoded-ahead texture waits for its first draw before it is dropped.
  static constexpr uint64_t kPrefetchHoldFrames = 120;
  // The lookahead's gate. A burst: this many new textures in a row, each within kBurstGapDraws
  // executed draws of the one before; the lookahead then stays on for kPrefetchHotDraws draws
  // after the last. CHECK: the three numbers are guesses from the frame log's creations per frame
  // (one to four in about 10 % of the frames, 10 or more in 0.7 %, 20 or more, the frames that take
  // 7-25 ms, in 0.3 %), not from where in a frame the creations fall; with the creations spread
  // evenly over each frame's draws they keep the lookahead on for 0.6-0.7 % of the draws and let
  // 3-4 % of a big burst's textures be decoded in place before it starts (the textures line prints
  // the draws it was on for).
  static constexpr uint32_t kBurstCreations = 4;
  static constexpr uint64_t kBurstGapDraws = 512;
  static constexpr uint32_t kPrefetchHotDraws = 1024;
  // A texture whose guest data (base and mips) is smaller than this is left to its draw. Handing a
  // texture to the pool costs the render thread work its draw would not do (the checks, the plan
  // and the job, the wake-up: 9-11 us measured per texture, stut2r-samp-pool against -nopool,
  // unprobed render-thread time 4.6 against 4.0 ms in the 53-texture burst frames and 23.7 against
  // 14.8 ms in the 990-texture frame; about 3-4 us estimated after the changes that cut it), and
  // decoding takes about 0.3 us per KiB (9.6 ms for the 27.8 MB of that frame), so under about
  // 10 KiB the decode a job takes off the render thread is worth less than the job costs.
  // CHECK: the 8 KiB is that arithmetic, kept under the break-even, not a measurement; the
  // textures line's "too small" count and the burst frames' cpu_ms with the pool on are what to read.
  static constexpr uint64_t kPrefetchMinBytes = 8u << 10;
  // A new entry was made (Create, by a draw or by the lookahead): the gate's streak.
  void NoteCreated() {
    if (!pool_.running()) {
      return;
    }
    create_streak_ = draw_clock_ - last_create_clock_ <= kBurstGapDraws ? create_streak_ + 1 : 1;
    last_create_clock_ = draw_clock_;
    if (create_streak_ >= kBurstCreations) {
      prefetch_hot_ = kPrefetchHotDraws;
    }
  }
  uint64_t draw_clock_ = 0;         // draws executed (DrawExecuted)
  uint64_t last_create_clock_ = 0;  // ... when the last entry was made
  uint32_t create_streak_ = 0;
  uint32_t prefetch_hot_ = 0;       // draws left of the lookahead; 0: off
  uint64_t epoch_ = 1;
  std::array<uint32_t, kGenerationBuckets> product_generations_{};
  uint32_t slot_ = 0;
  uint64_t frame_ = 1;
  std::vector<TextureKey> evict_scan_;
  size_t evict_cursor_ = 0;

  uint64_t override_binds_ = 0;
  // The memoized fetches of the products an override replaces are bound again.
  void BumpOverridePages(const Override& override) {
    if (override.product) {
      BumpProductGeneration(override.page);
    }
    if (override.other_product) {
      BumpProductGeneration(override.other_page);
    }
  }

  Override override_;
  bool override_active_ = false;
  TextureViews override_views_;  // of override_.texture, per host swizzle

  TextureMods mods_;
  // By content hash; null = no file for it, or its file was refused.
  std::unordered_map<uint64_t, std::unique_ptr<Replacement>> replacements_;
  std::unordered_set<uint64_t> dumped_;  // hashes written this session
  std::atomic<bool> dump_requested_{false};
  std::atomic<bool> reload_requested_{false};
  std::atomic<bool> dump_all_requested_{false};
  uint64_t dump_frame_ = 0;  // the frame a requested dump covers (0: none)

  struct Stats {
    puddle_mask::FallbackCounts puddle_fallback{};  // draw bindings that kept their original mask
    uint64_t puddle_draws = 0, puddle_draw_ns = 0, puddle_decodes = 0, puddle_decode_ns = 0, puddle_selected = 0;
    uint64_t lookups = 0;  // Bind2D calls (the Scene's memo misses)
    uint64_t product_hits = 0;
    uint64_t product_reduced = 0;  // ... bound through a copy reduced to the reader's scale
    uint64_t product_own_scale = 0;  // ... of a side view, bound as it is for another scale's reader
    uint64_t memory_hits = 0;
    uint64_t created = 0;
    uint64_t uploads = 0;
    uint64_t upload_bytes = 0;
    uint64_t decompressed = 0;   // textures decompressed to RGBA8
    uint64_t invalidations = 0;
    uint64_t hashes = 0;
    uint64_t hashed_bytes = 0;
    uint64_t to_hashed = 0;
    uint64_t to_watched = 0;
    uint64_t evicted = 0;
    uint64_t failures = 0;
    uint64_t reinterpretations = 0;  // memory read under an active product (not held by
                                     // the resolve memory)
    uint64_t from_resolve_memory = 0;      // decoded from the resolve memory
    uint64_t resolve_memory_unsupported = 0;
    uint64_t decode_ns = 0;
    uint64_t replaced_binds = 0;       // bindings of a mod's replacement
    uint64_t replacements_loaded = 0;  // replacement files uploaded
    uint64_t dumped = 0;               // textures written to the dump folder
    uint64_t verified = 0;             // levels decoded twice (mcla_gpu_texture_decode_verify)
    uint64_t verify_mismatches = 0;    // ... whose two decodes differed
    uint64_t prefetched = 0;           // textures handed to the pool
    uint64_t prefetch_bytes = 0;       // ... their decoded bytes
    uint64_t prefetch_used = 0;        // uploads that took the pool's levels
    uint64_t prefetch_dropped = 0;     // ... that found them stale or incomplete (decoded again)
    uint64_t prefetch_wait_ns = 0;     // the render thread waiting in Upload for a worker / decoding a job no worker had started
    uint64_t prefetch_draws = 0;       // draws executed with the lookahead on
    uint64_t prefetch_looked = 0;      // fetch constants the lookahead was handed
    uint64_t prefetch_small = 0;       // new textures left to their draws for being under kPrefetchMinBytes
  };
  Stats stats_;
  Made made_;
};

}  // namespace mcla::gpu
