#pragma once
// ===========================================================================
// MCLA GPU renderer -- the resolve bridge: what the guest rendered, as textures
// ===========================================================================
// On the console a resolve
// (D3DDevice_Resolve, sub_82420BA8) copies an EDRAM rectangle into a texture
// in memory; every later fetch of that texture reads it. Here the copy never
// reaches guest memory in this path: it goes into a PRODUCT -- a host
// texture keyed exactly as the fetches of the destination will be keyed
// (TextureKey; 10280 of 10280 fetches in the bench census read a resolve
// destination with its own fetch constant), with every mip of the destination,
// in the host format the texture cache uses for that format (format.h).
//
// The copy is a full-screen pass over the product level's rectangle
// (host_passes.h, hlsl/resolve_ps.hlsl): the EDRAM target is read through its
// shader views (edram.h SampleSlots), samples selected and averaged as the
// guest asked, the exponent bias applied, red and blue swapped when the
// destination's swizzle does not start with X, and the value written as the
// destination's fetch will read it -- quantized as Xenia packs it, so the host
// target stores it exactly; depth copied raw (depth24 << 8 | stencil) and read
// as k_24_8, k_24_8_FLOAT, k_8_8_8_8 or k_32_FLOAT. Then the clears the call
// asked for (0x100 colour on the source target, 0x200 depth and stencil),
// with the clear records' rule (edram.h EncodeColorClear); 0x2000 = only the
// clears. The rectangle is the guest's, x0/y0 down and x1/y1 up to 8 (the
// hardware's granularity; the IDB rounds x1/y1, Xenia both); destination =
// source - (x0, y0) + point.
//
// Versioned in time: the same memory is resolved into with different shapes
// within a frame (the shadow atlas and the post-processing targets share one
// pool; the front buffer takes a float16 copy of the scene and then the 8888
// UI composite). A product is ACTIVE -- found by fetches -- until a resolve
// writes an overlapping range with another key, which deactivates it; an
// inactive product waits in a reservoir for its key to be resolved again
// (re-creating textures twice a frame would be the wrong cost) and dies after
// kEvictFrames frames unused. A CPU write into an active product's range (the
// write watch, armed at every activation) deactivates it too: the fetch goes
// back to memory, which is what the guest wrote there (logged four times,
// counted). Seen while driving: the vinyl work area (1024x1024 and 512x512 at
// one address), which the CPU locks and distills in place -- it reads memory
// that does not hold the image until it is written back.
//
// Not done (logged once, counted; none in the measured frames): 3D or array
// destinations, a slice other than 0, destination formats outside the
// conversions above, a destination offset that is not a whole number of 32x32
// tiles (the console's addressing would scatter it; copied as a plain offset).
//
// The copy pass's pipelines (one per source kind and destination format) are
// made ahead of the first resolve, on the host builder thread (host_precache.h).
//
// Threading: render thread only, after Initialize; MakePipeline and
// MakeReducePipeline also run on the host builder thread and read only the
// shaders and the HostPasses that Initialize made.
// ===========================================================================

#include <array>
#include <functional>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <plume_render_interface.h>

#include "edram.h"
#include "guest_memory.h"
#include "host_passes.h"
#include "records.h"
#include "region_index.h"
#include "resolve_variants.h"
#include "textures.h"

namespace mcla::gpu {

class BindlessHeap;
class Device;
class EdramTargets;
class FrameRing;
class HostPasses;
class PassTiming;
class ResolveMemory;

class ResolveCache {
  friend struct ResolveFramebufferFailureTest;
 public:
  static constexpr uint64_t kEvictFrames = 600;

  struct Product {
    TextureKey key;
    plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
    // Host texels per guest texel, each way: the scale of the
    // EDRAM targets its resolves read. The texture is scale.Edge(key.width) wide.
    Scale scale;
    std::unique_ptr<plume::RenderTexture> texture;
    TextureViews views;  // sampling views, per host swizzle
    // Render target views and framebuffers, per level.
    std::vector<std::unique_ptr<plume::RenderTextureView>> level_views;
    std::vector<std::unique_ptr<plume::RenderFramebuffer>> level_framebuffers;
    plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
    bool active = false;
    // Guest ranges the destination occupies: base and mips.
    uint32_t ranges[2][2] = {};
    RegionIndex::Id region_ids[2] = {RegionIndex::kNone, RegionIndex::kNone};
    uint64_t last_frame = 0;
    // Per level, the 8x8 cells resolves wrote since the product was last
    // activated: a fetch of a level with cells missing reads
    // texels the product does not hold for this activation -- on the console,
    // whatever memory had there.
    struct Coverage {
      uint32_t cells_x = 0;
      uint32_t cells_y = 0;
      uint32_t covered = 0;
      uint64_t last_write_frame = 0;
      std::vector<uint64_t> bits;  // row-major, cells_x per row, 64 per word
      bool complete() const { return covered == cells_x * cells_y; }
    };
    std::vector<Coverage> coverage;
    // Reach (only with mcla_gpu_edram_aliasing): per level, the
    // 8x8 cells an inherited resolve wrote and no clean one wrote since --
    // texels that are, on the console, another EDRAM identity's bytes.
    std::vector<Coverage> inherited;
    // Copies for readers at another resolution scale (ReducedSlot): level 0
    // at `scale` host texels per guest texel, each texel the mean of the
    // product's block over it, by area -- or, for a product a depth source
    // made, the texel at the block's centre (a mean of depths is no depth),
    // which also enlarges a depth product below 1x for a larger reader --
    // remade after each resolve into the product.
    struct Reduced {
      Scale scale = Scale::None();
      HostImage image;
      TextureViews views;   // sampling views, per host swizzle
      uint64_t made_from = 0;  // the product's `writes` it was made from
    };
    std::vector<std::unique_ptr<Reduced>> reduced;
    uint64_t writes = 0;        // resolves into it
    bool depth_source = false;  // the last resolve into it read an EDRAM depth target
    // The last resolve into it read a member of a side view class (side_views.h: the shadow
    // cascades, the environment map, the road reflection). Such a product is READ AT ITS OWN SCALE:
    // TextureCache::Bind2D binds it as it is for a reader at any scale -- no reduced copy (which
    // would give back the guest's density, and for a product with mip levels no texture at all) and
    // no enlarged one. The fetches of these views are UV lookups, which need nothing else; the
    // sampler is the guest's.
    SideView source_view = SideView::kNone;
    bool own_scale() const { return source_view != SideView::kNone; }
    // The log has said the size of this product as a side view's (once for each time it is made: a
    // product made again at another scale is a new one).
    bool own_scale_logged = false;
    bool sun_atlas = false;
  };

  struct CaptureWrite {
    const Product* product = nullptr;
    EdramKey source;
    uint32_t level = 0;
    uint32_t width = 0, height = 0;
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool pre_tone_scene = false;
    float gain = 1.0f;       // a colour copy: 2 to its exponent bias
    bool swap_rb = false;    // red and blue change places
    bool ceiling_7e3 = false;  // the source is held to the console's 7e3 range first
  };

  ResolveCache() = default;
  ~ResolveCache();
  ResolveCache(const ResolveCache&) = delete;
  ResolveCache& operator=(const ResolveCache&) = delete;

  bool Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, GuestMemory& memory,
                  TextureCache& textures, EdramTargets& edram, HostPasses& passes,
                  PassTiming& pass_timing, ResolveMemory& resolve_memory);
  // GPU idle, FrameRing drained, before the BindlessHeap shuts down.
  void Shutdown();

  void BeginFrame(uint32_t slot);
  ResolveMemory& memory() const { return *resolve_memory_; }

  // What one Execute did that a caller outside this file may want to see: the ambient occlusion
  // (ao.h) runs at the game's mid-scene depth copy and reads the very target the copy read.
  struct Summary {
    const Product* visual_scene = nullptr;
    uint32_t visual_y0 = 0, visual_y1 = 0;
    bool visual_swap_rb = false;
    // A copy of an EDRAM depth target was recorded: the fields below are valid.
    bool depth_copy = false;
    EdramTargets::Target* source = nullptr;  // the target it read; valid until the next change
    EdramKey source_key;
    uint32_t sample_slot = 0;    // its depth plane's bindless slot
    uint32_t stencil_slot = 0;   // its stencil plane's
    uint32_t host_sample = 0;    // the host sample the copy read for guest sample 0
    uint32_t dest_address = 0;   // the destination texture's first byte in guest memory
    uint32_t dest_format = 0;    // its texture format (xenos::TextureFormat)
    uint32_t dest_width = 0;
    uint32_t dest_height = 0;
    // The rectangle read, in the source's guest pixels.
    int32_t x0 = 0;
    int32_t y0 = 0;
    int32_t x1 = 0;
    int32_t y1 = 0;
    // The same call also clears the depth and stencil of the source, after the copy.
    bool clears_depth = false;
    // The same call cleared the main view's colour, after the copy.
    bool clears_main_colour = false;
  };

  // Executes a resolve record into `list` (null: the device is lost; counted).
  // Records outside any render pass and leaves none open; it binds its own
  // pipeline state, which the caller binds again. `float_scene`: this frame can carry HDR's
  // float scene (HdrToneMap::FloatSceneLikely), which wants the range of a 7e3 colour above the
  // console's, so a 7e3 source is not clamped to it (kFlagSourceCeiling7e3).
  Summary Execute(const ResolveRecord& record, plume::RenderCommandList* list,
                  bool float_scene, bool capture_hdr = false, CaptureWrite* capture = nullptr);

  // Takes the write notifications (TextureCache::Sync calls it once per draw).
  void Sync() { DrainInvalidations(); }
  // The active product a fetch of `key` reads, or null: the product of that
  // very key, or the active product of the same image (the key without its
  // mip fields) whose levels include the fetch's -- the reflection's resolve
  // writes a 4-level texture and a pass reads its base through a fetch with no
  // mips. Its first key.levels() levels are what the fetch sees. A key without
  // a base (the SDK drops it when the fetch's mip range starts above level 0)
  // is looked up again with `image_base_page`, the fetch's own base: the
  // game's mip chain pass reads level N-1 that way, and the
  // sampler keeps level 0 unread.
  Product* Find(const TextureKey& key, uint32_t image_base_page);
  // The key without its mip fields (base, size, format, layout).
  static TextureKey ImageKey(const TextureKey& key);
  // The bindless slot of `product` seen at `scale` with `host_swizzle`: its
  // copy at that scale -- reduced from a larger product, or enlarged by the
  // nearest texel from a smaller depth-source one -- made, or made again after
  // a resolve into the product, into `list` (outside any render pass;
  // *recorded tells that the list's framebuffer and pipeline state were
  // changed). Only level 0 is copied: a fetch of more levels gets
  // kInvalidBindlessSlot and *why.
  uint32_t ReducedSlot(Product& product, Scale scale, uint32_t levels, uint16_t host_swizzle,
                       plume::RenderCommandList* list, bool* recorded, std::string* why);
  // Downsample a readable colour image to half width and height. Outside a render pass.
  bool DownsampleColorByTwo(plume::RenderCommandList* list, const HostImage& source,
                            HostImage& destination);
  // An active product whose guest range shares a byte with [start, start +
  // length), or null (the reinterpretation report).
  const Product* FindOverlap(uint32_t start, uint32_t length);
  // A capture's resolve write token, and whether the guest can also hold its
  // specular copy. A refresh must have written every mip this resolve frame.
  struct EnvProducts {
    uint64_t map_write = 0;
    bool ready_to_hold = false;
  };
  EnvProducts CheckEnvProducts(Scale map_scale, bool refreshed);

  struct HudMapCopy {
    TextureKey key;
    uint32_t flags = 0;
    uint32_t source_info = 0;
    bool swap_rb = false;
    bool operator==(const HudMapCopy&) const = default;
  };
  static std::optional<HudMapCopy> DescribeHudMapCopy(const ResolveRecord& record);
  uint64_t HudMapWritten(const HudMapCopy& copy);
  bool ReplayHudMap(const HudMapCopy& copy, uint64_t written, plume::RenderCommandList* list);

  // A lock record: the CPU locked a range that
  // holds a resolve destination. The resolve memory copies the range's pages
  // with bytes guest memory lacks into guest memory before the guest thread
  // (which waits for this record) reads them. `submit_recorded` sends the GPU
  // work recorded so far to the queue (the resolves and the encode batch among
  // it); it is called only when there is something to write. Waits for the GPU.
  void OnLock(const LockRecord& record, const std::function<void()>& submit_recorded);

  // Reach: the resolves the EDRAM map found inherited -- right
  // after their Note (Execute calls it) or at their section's EndTiling (the
  // Scene does) -- mark what they wrote: the product's cells and the resolve
  // memory's pages. Their readers are reported through EdramTargets::NoteReach.
  void DrainInherited();

  std::string TakeSummary(uint64_t frames);

  // The video memory budget's calls (vram_budget.h); render thread, at the
  // start of a frame. Trim releases the inactive products nothing resolved into
  // or fetched for `idle_frames` frames, the longest idle first, until about
  // `bytes` are released or `max_items` products are; a product is made again,
  // empty, when its key is resolved again. The active ones stay.
  TrimResult Trim(uint64_t idle_frames, uint64_t bytes, uint32_t max_items);
  // Host bytes of the products and their reduced copies.
  uint64_t HeldBytes() const;

 private:
  // Conversions, as resolve_ps.hlsl numbers them (resolve_variants.h holds the table that picks one).
  using Mode = resolve_variants::Mode;
  using enum resolve_variants::Mode;
  enum ModeFlags : uint32_t {
    kFlagSwapRedBlue = 1u << 8,
    kFlagGammaSource = 1u << 9,
    kFlagSourceFloat24 = 1u << 10,
    kFlagDestFloat24 = 1u << 11,
    // The source is a colour target whose clamp floor is 0 and that the host keeps as float16
    // (k_2_10_10_10_FLOAT, k_8_8_8_8_GAMMA): the guest's render target never holds a NaN -- what
    // is written to it is clamped, and max(NaN, 0) is 0 -- so each sample is read as 0 where the
    // host kept a NaN. Xenia's host-render-target path does the same where it packs the target
    // into the EDRAM (UnclampedFloat32To7e3), per sample, before the resolve averages them.
    kFlagSourceNanToZero = 1u << 12,
    // The source is a 7e3 colour target (k_2_10_10_10_FLOAT). The console's target holds 0 to
    // 31.875 in red, green and blue (the colour times 2^exp_bias; the game's bias is 4, so a
    // colour of 1.99 at most); the host's float16 holds up to 65504. Each sample is clamped to
    // the console's range before the samples are summed. Xenia does the same wherever it packs
    // 7e3 (UnclampedFloat32To7e3, resolve_direct.xesli).
    kFlagSourceCeiling7e3 = 1u << 13,
  };
  struct Push {
    uint32_t source;
    uint32_t stencil;
    int32_t offset_x;
    int32_t offset_y;
    uint32_t samples;
    float scale;
    uint32_t mode;
    // Host pixels of the half-pixel gap of a scaled source: the
    // copy reads its first columns and rows from column/row `fill`. 0 = none.
    uint32_t fill;
  };
  static_assert(sizeof(Push) == 32);

  enum class Failure : uint8_t {
    kDeviceLost,
    kUnreadable,       // the record's source header or destination could not be read
    kNoSource,         // the source surface is not bound
    kSourceFormat,     // a source target the host does not make
    kDestination,      // a destination this bridge does not handle (see top)
    kConversion,       // a source/destination pair with no conversion
    kProduct,          // the product texture, a view or a framebuffer not made
    kSourceView,       // the source target's shader views not made
    kPipeline,
    kCount,
  };

  // `scale`: the source target's; a product made at another
  // scale is made again.
  Product* Activate(const TextureKey& key, plume::RenderFormat format, Scale scale,
                    plume::RenderCommandList* list, std::string* why);
  bool AllocateProductImages(Product& product, const plume::RenderTextureDesc& desc,
                             std::string* why);
  plume::RenderFramebuffer* LevelFramebuffer(Product& product, uint32_t level);
  // The copy pass's pipeline for a source and a destination format: the first
  // use takes it from the host precache (host_precache.h), where Initialize
  // listed the variants a session uses, or makes it. Null when it failed.
  plume::RenderPipeline* Pipeline(bool depth, bool msaa, plume::RenderFormat format);
  // The creation itself (also called on the host builder thread).
  std::unique_ptr<plume::RenderPipeline> MakePipeline(bool depth, bool msaa,
                                                      plume::RenderFormat format);
  std::unique_ptr<plume::RenderPipeline> MakeReducePipeline(plume::RenderFormat format);
  // Lists the pipelines above that a session makes (Initialize).
  void ListPrecache();
  void TransitionProduct(plume::RenderCommandList* list, Product& product,
                         plume::RenderTextureLayout layout);
  void Fail(Failure failure, const std::string& detail);
  void DrainInvalidations();
  void Deactivate(Product& product);
  // Find without the counters: the exact key, then the same image.
  Product* FindImage(const TextureKey& key);
  // What fetches of the product's pages bind changed (the Scene's memo).
  void BumpGenerations(const Product& product);
  // The reduction pass's pipeline for a target of `format`; null on failure.
  plume::RenderPipeline* ReducePipeline(plume::RenderFormat format);
  // Hands the reduced copies back (slots to the heap, objects to the FrameRing).
  void ReleaseReduced(Product& product);
  void IndexRanges(Product& product);
  void UnindexRanges(Product& product);
  // Host bytes of the product's texture and of its reduced copies.
  static uint64_t ProductBytes(const Product& product);
  // Hands the product's objects back (slots to the heap, objects to the
  // FrameRing); the caller erases it.
  void RetireProduct(Product& product);
  void EvictSome();

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  GuestMemory* memory_ = nullptr;
  GuestMemory::Subscriber subscriber_ = GuestMemory::kNoSubscriber;
  TextureCache* textures_ = nullptr;
  EdramTargets* edram_ = nullptr;
  HostPasses* passes_ = nullptr;
  PassTiming* pass_timing_ = nullptr;
  ResolveMemory* resolve_memory_ = nullptr;
  // Pixel shaders: [depth][msaa].
  std::unique_ptr<plume::RenderShader> shaders_[2][2];
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> pipelines_;
  // The reduction pass (hlsl/reduce_ps.hlsl) and its pipelines by format.
  std::unique_ptr<plume::RenderShader> reduce_shader_;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> reduce_pipelines_;
  // Products read at a smaller scale with more than one level, logged once
  // each (the first 16).
  std::unordered_set<TextureKey, TextureKeyHash> reduced_levels_logged_;

  std::unordered_map<TextureKey, std::unique_ptr<Product>, TextureKeyHash> products_;
  // Active products by ImageKey (at most one: two would overlap).
  std::unordered_map<TextureKey, Product*, TextureKeyHash> active_by_image_;
  RegionIndex regions_;  // ranges of ACTIVE products only
  std::vector<std::vector<Product*>> region_owners_;  // by region id
  std::vector<GuestMemory::Range> drained_;
  std::vector<Product*> scratch_hits_;
  uint64_t frame_ = 1;
  uint64_t hud_map_held_frame_ = 0;
  std::array<uint32_t, size_t(Failure::kCount)> failures_logged_{};
  uint32_t cpu_writes_logged_ = 0;
  // Keys found with a level not wholly written since activation, logged once
  // each (the first 16).
  std::unordered_set<TextureKey, TextureKeyHash> incomplete_logged_;
  // Sources whose surface header was made at another pitch/MSAA than the
  // device's RB_SURFACE_INFO, logged once each (the first 16).
  std::unordered_set<uint64_t> other_pitch_logged_;
  // Half-pixel fill: the first scaled copy's PA_SU_VTX_CNTL,
  // logged once; sources a scaled copy reads away from the target's origin
  // outside a tiled section, once each (the first 16) -- there a gap at the
  // copy's own origin is not the target's and the fill does not reach it.
  bool fill_first_logged_ = false;
  bool fill_no_register_logged_ = false;
  std::unordered_set<uint64_t> fill_offset_logged_;
  // mcla_gpu_census_scale: copies of an image of the screen moved from
  // their source, logged once per destination, level and offset (the first 64).
  bool census_scale_ = false;
  std::unordered_set<uint64_t> census_moved_logged_;
  // Locked ranges (address << 32 | size), logged once each (the first 32).
  std::unordered_set<uint64_t> locks_logged_;
  std::vector<Product*> lock_hits_;
  uint32_t write_back_logged_ = 0;
  uint32_t write_back_serial_ = 0;  // write-backs, for mcla_gpu_lock_dump's file names
  std::vector<uint8_t> dump_scratch_;
  // Reach (only with the detector): the last copies by number
  // (EdramEvent::resolve), long enough to outlive a tiled section; the
  // numbers taken from the map; the destinations reported inherited (the
  // first 16).
  struct RecentResolve {
    uint32_t id = 0;
    TextureKey key;
    uint32_t level = 0;
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  };
  static constexpr uint32_t kRecentResolves = 64;
  std::array<RecentResolve, kRecentResolves> recent_{};
  uint32_t resolve_serial_ = 0;
  std::vector<uint32_t> inherited_ids_;
  std::unordered_set<TextureKey, TextureKeyHash> inherited_logged_;
  bool recent_lost_logged_ = false;

  struct Stats {
    uint64_t resolves = 0;
    uint64_t hud_map_drawn = 0;
    uint64_t hud_map_held = 0;
    uint64_t hud_map_reads = 0;
    uint64_t copies = 0;
    uint64_t clear_only = 0;
    uint64_t color_clears = 0;
    uint64_t depth_clears = 0;
    std::array<uint64_t, kModeCount> modes{};
    std::array<uint64_t, size_t(Failure::kCount)> failures{};
    uint64_t created = 0;
    uint64_t remade_for_scale = 0;    // a resolve of another scale into a product (24.41)
    uint64_t activated = 0;           // products found by fetches again (new or back)
    uint64_t deactivated_by_overlap = 0;
    uint64_t deactivated_by_cpu = 0;
    uint64_t partial = 0;             // copies that do not cover their whole level
    uint64_t half_pixel_filled = 0;   // copies of a scaled source with the gap filled (24.43)
    uint64_t census_moved = 0;        // copies of a screen image moved from their source
    uint64_t depth_fractional_kept = 0;  // depth copies at a fractional scale whose encode would
                                         // read a pixel the pass did not write: encoded at once
    uint64_t misaligned = 0;          // destination offset not in whole 32x32 tiles
    uint64_t from_registers = 0;      // source surface not bound: taken from the registers
    uint64_t other_pitch = 0;         // source surface made at another pitch/MSAA than the
                                      // device's RB_SURFACE_INFO, which the copy reads
    uint64_t locks = 0;               // lock records (CPU locks of resolve destinations)
    uint64_t locks_on_products = 0;   // ... of a range an active product covers
    uint64_t locks_written_back = 0;  // ... that wrote something back
    uint64_t pages_written_back = 0;
    uint64_t write_back_ns = 0;       // the guest's wait, submit to written
    uint64_t write_back_max_ns = 0;
    uint64_t write_back_failures = 0; // locks whose copy could not be made (logged)
    uint64_t found_by_image = 0;      // fetches served the first levels of a product
    uint64_t found_by_image_base = 0; // ... of which by the base the SDK dropped
    uint64_t found_incomplete = 0;    // ... of a level not wholly written since activation
    uint64_t pixels = 0;
    uint64_t host_pixels = 0;
    uint64_t texture_copies = 0;
    uint64_t texture_copy_pixels = 0;
    uint64_t finds = 0;
    uint64_t found = 0;
    uint64_t evicted = 0;
    uint64_t evictions_put_off = 0;  // an encode still waiting reads the product (24.45)
    uint64_t reduced_made = 0;       // reduced copies made (or made again after a resolve)
    uint64_t reduced_created = 0;    // ... of which new images
  };
  Stats stats_;
};

}  // namespace mcla::gpu
