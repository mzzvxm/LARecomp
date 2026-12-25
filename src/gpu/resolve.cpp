// MCLA GPU renderer -- the resolve bridge. See resolve.h.
//
// Semantics: the guest's D3DDevice_Resolve (sub_82420BA8, read in the IDB,
// and 24.28) for the arguments, the rectangle and the clears;
// Xenia's resolve (ReXGlue SDK src/graphics/util/draw.cpp GetResolveInfo and
// SanitizeCopySampleSelect; Xenia's shaders resolve.xesli, resolve_full_*.xesli
// and host_depth_store_*.xesli for the sample order; Copyright Ben Vanik and
// the Xenia authors, BSD-3-Clause) for what the copy writes.

#include "resolve.h"
#include "cascade_schedule.h"
#include "env_fallback_rules.h"
#include "env_hold_link.h"
#include "hud_map_hold.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>

#include <chrono>
#include <filesystem>
#include <fstream>

#include "settings/larecomp_settings.h"
#include <rex/platform/file.h>
#include <rex/xenos/texture.h>
#include <rex/xenos/register.h>
#include <rex/xenos/fetch.h>
#include <rex/xenos/format.h>
#include <rex/logging/log_category.h>

#include "cache_insert.h"
#include "cpu_timing.h"
#include "descriptors.h"
#include "device.h"
#include "draw_decode.h"
#include "draw_state.h"
#include "edram.h"
#include "side_view_ui_map.h"
#include "format.h"
#include "pass_timing.h"
#include "resolve_memory.h"
#include "frame.h"
#include "host_passes.h"
#include "host_shaders.h"
#include "temporal_backend.h"
#include "temporal_identities.h"
#include "texture_decode.h"
#include "watch.h"
#include "../mc_engine/hooks/vinyl_trace.h"


namespace mcla::gpu {

namespace xe = rex::xenos;
namespace xreg = rex::xenos::reg;
using rex::xenos::FormatInfo;

namespace {

// The host's standard sample positions (D3D, also Vulkan's standard ones; the
// host programs none, 24.38), in 1/16 pixel from the centre, by sample index.
struct SamplePosition {
  int8_t x, y;
};
constexpr SamplePosition kPositions2[2] = {{4, 4}, {-4, -4}};
constexpr SamplePosition kPositions4[4] = {{-2, -6}, {6, -2}, {-6, 2}, {2, 6}};
constexpr SamplePosition kPositions8[8] = {{1, -3}, {-1, 3}, {5, 1},  {-3, -5},
                                           {-5, 5}, {-7, -1}, {3, 7}, {7, -7}};

const SamplePosition* Positions(uint32_t samples) {
  return samples >= 8 ? kPositions8 : samples >= 4 ? kPositions4 : kPositions2;
}

// Guest sample `s` of a `guest`-sample target: the host sample of a
// `host`-sample texture that stands for it. With the guest's count it is
// Xenia's order (2x: guest 0 is host 1; 4x: guest s is host
// ((s & 1) << 1) | (s >> 1)); with another count the host sample
// nearest to where that one sits, which for fewer host samples than the guest's
// is the host sample two or more guest samples share (4x on 2: guest 0 and 1 on
// host 1, guest 2 and 3 on host 0); with one host sample, that one.
uint32_t HostSampleOf(uint32_t s, uint32_t guest, uint32_t host) {
  if (guest <= 1 || host <= 1) {
    return 0;
  }
  const uint32_t same = guest >= 4 ? (((s & 1) << 1) | (s >> 1)) : (s == 0 ? 1u : 0u);
  if (host == guest) {
    return same;
  }
  const SamplePosition at = Positions(guest)[same];
  const SamplePosition* candidates = Positions(host);
  uint32_t best = 0;
  int32_t best_distance = INT32_MAX;
  for (uint32_t i = 0; i < host; ++i) {
    const int32_t dx = candidates[i].x - at.x, dy = candidates[i].y - at.y;
    const int32_t distance = dx * dx + dy * dy;
    if (distance < best_distance) {
      best_distance = distance;
      best = i;
    }
  }
  return best;
}

const char* FailureName(uint32_t f) {
  static const char* const kNames[] = {
      "device lost",           "record unreadable",       "source surface not bound",
      "source target not made", "destination not handled", "no conversion for the pair",
      "product not made",      "source views not made",   "pipeline not made",
  };
  return f < std::size(kNames) ? kNames[f] : "?";
}

const char* ModeName(uint32_t m) {
  static const char* const kNames[] = {"8888",       "1555",      "8",    "float",
                                       "red32",      "depth",     "depth->8888 raw",
                                       "depth->32f bits", "float32x2"};
  return m < std::size(kNames) ? kNames[m] : "?";
}

int32_t FloorTo8(int32_t v) {
  return v >= 0 ? (v & ~7) : -((-v + 7) & ~7);
}

using Clock = std::chrono::steady_clock;

bool TraceVinylKey(const TextureKey& key) {
  return larecomp::vinyl_trace::Enabled() &&
         larecomp::vinyl_trace::Matches(key.base_page, key.mip_page, key.width, key.height,
                                        key.format, key.mip_max_level);
}

uint64_t AlignUp(uint64_t v, uint64_t a) {
  return (v + a - 1) / a * a;
}

// mcla_gpu_lock_dump: one written-back level of an R8G8B8A8 product as a
// 32-bit top-down TGA (BGRA), from the readback rows.
void DumpLevelTga(uint32_t serial, const TextureKey& key, uint32_t level, uint32_t width,
                  uint32_t height, const uint8_t* rgba, uint32_t row_pitch) {
  const std::filesystem::path path =
      rex::platform::GetExecutableFolder() /
      std::format("mcla_gpu_lock_{:04}_{:08x}_{}x{}_L{}.tga", serial, key.base_page << 12,
                  key.width, key.height, level);
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    REXLOG_ERROR("[gpu] lock dump: {} could not be written", path.string());
    return;
  }
  uint8_t header[18] = {};
  header[2] = 2;  // uncompressed true colour
  header[12] = uint8_t(width);
  header[13] = uint8_t(width >> 8);
  header[14] = uint8_t(height);
  header[15] = uint8_t(height >> 8);
  header[16] = 32;
  header[17] = 0x28;  // 8 alpha bits, top-left origin
  out.write(reinterpret_cast<const char*>(header), sizeof(header));
  std::vector<uint8_t> row(size_t(width) * 4);
  for (uint32_t y = 0; y < height; ++y) {
    const uint8_t* src = rgba + size_t(y) * row_pitch;
    for (uint32_t x = 0; x < width; ++x) {
      row[x * 4 + 0] = src[x * 4 + 2];
      row[x * 4 + 1] = src[x * 4 + 1];
      row[x * 4 + 2] = src[x * 4 + 0];
      row[x * 4 + 3] = src[x * 4 + 3];
    }
    out.write(reinterpret_cast<const char*>(row.data()), std::streamsize(row.size()));
  }
}

// Reach: sets the 8x8 cells [x0, x1) x [y0, y1) of a level of
// `level_width` x `level_height` texels touches, or clears the ones it covers
// whole (a cell at the level's edge is whole when the rectangle reaches the
// edge).
void UpdateInheritedCells(ResolveCache::Product::Coverage& c, uint32_t level_width,
                          uint32_t level_height, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                          bool set) {
  if (x1 <= x0 || y1 <= y0 || c.bits.empty()) {
    return;
  }
  const uint32_t ux0 = uint32_t(std::max(x0, 0)), uy0 = uint32_t(std::max(y0, 0));
  const uint32_t ux1 = uint32_t(x1), uy1 = uint32_t(y1);
  const uint32_t cx0 = set ? ux0 / 8 : (ux0 + 7) / 8;
  const uint32_t cy0 = set ? uy0 / 8 : (uy0 + 7) / 8;
  const uint32_t cx1 =
      std::min(set || ux1 >= level_width ? (ux1 + 7) / 8 : ux1 / 8, c.cells_x);
  const uint32_t cy1 =
      std::min(set || uy1 >= level_height ? (uy1 + 7) / 8 : uy1 / 8, c.cells_y);
  for (uint32_t cy = cy0; cy < cy1 && cx0 < cx1; ++cy) {
    size_t bit = size_t(cy) * c.cells_x + cx0;
    const size_t end = size_t(cy) * c.cells_x + cx1;
    while (bit < end) {
      const uint32_t shift = uint32_t(bit & 63);
      const size_t take = std::min<size_t>(64 - shift, end - bit);
      const uint64_t mask = (take == 64 ? ~uint64_t(0) : ((uint64_t(1) << take) - 1)) << shift;
      uint64_t& word = c.bits[bit >> 6];
      if (set) {
        c.covered += uint32_t(std::popcount(mask & ~word));
        word |= mask;
      } else {
        c.covered -= uint32_t(std::popcount(mask & word));
        word &= ~mask;
      }
      bit += take;
    }
  }
}

// The reduction's destination formats listed when the render scale is not 1x
// (ResolveCache::ListPrecache): the formats of the three common products.
constexpr plume::RenderFormat kListedReduces[] = {
    resolve_variants::kRgba8, resolve_variants::kRgba16F, resolve_variants::kR32F};

using resolve_variants::PipelineKeyOf;  // a copy pipeline's key in ResolveCache::pipelines_

// Their names: the debug name, and the entry's in the host precache's log.
std::string ResolvePipelineName(bool depth, bool msaa, plume::RenderFormat format) {
  return std::format("resolve {}{} -> {}", depth ? "depth" : "colour", msaa ? " msaa" : "",
                     format::PlumeFormatName(format));
}
std::string ReducePipelineName(plume::RenderFormat format) {
  return std::format("resolve product reduced -> {}", format::PlumeFormatName(format));
}

// One axis of a depth copy at a fractional scale. The depth encode reads, for the guest texel g of
// [x0, x1), the EDRAM sample max(floor((2 (g + offset) + 1) n / 40), fill) (resolve_memory_cs.hlsl;
// offset = the resolve's -dx). The resolve pass copied that sample to the product pixel
// sample - (Edge(x0 + offset) - Edge(x0)), but wrote only the pixels [Edge(x0), Edge(x1)). At a
// whole scale the pixel is always inside; at a fractional one the rounding of Edge can put the
// first or the last texel's pixel outside it (a copy that does not start at the target's
// origin, a scale below 1). The sample grows with g, so the two ends decide for the rectangle.
bool DepthSampleWritten(Scale scale, int32_t x0, int32_t x1, int32_t offset, uint32_t fill) {
  if (x1 <= x0 || x0 + offset < 0) {
    return false;
  }
  const int64_t shift =
      int64_t(scale.Edge(uint32_t(x0 + offset))) - int64_t(scale.Edge(uint32_t(x0)));
  const auto pixel = [&](int32_t g) {
    const int64_t sample =
        (2 * (int64_t(g) + offset) + 1) * int64_t(scale.n) / (2 * int64_t(Scale::kDenominator));
    return std::max<int64_t>(sample, int64_t(fill)) - shift;
  };
  return pixel(x0) >= int64_t(scale.Edge(uint32_t(x0))) &&
         pixel(x1 - 1) < int64_t(scale.Edge(uint32_t(x1)));
}

// The storage of every level of the texture a lock belongs to (its resource's own fetch
// constant), when the locked range is one of them; empty otherwise. The guest locks the levels
// one by one and each lock waits for the GPU: the first one reads the pages of the others in its
// own copy (ResolveMemory::WriteBack).
void LockReadAheadRanges(const GuestMemory& memory, const LockRecord& record,
                         std::vector<ResolveMemory::AddressRange>* ranges) {
  ranges->clear();
  const uint8_t* header =
      memory.Read(GuestMemory::ToPhysical(record.resource) + guest::kTextureFetchOffset, 24);
  if (!header) {
    return;
  }
  uint32_t d[6];
  for (uint32_t i = 0; i < 6; ++i) {
    d[i] = LoadBe32(header + 4 * i);
  }
  const TextureFetch fetch = ReadTextureFetch(d);
  if (!fetch.is_texture) {
    return;
  }
  const uint64_t lock_end = uint64_t(record.address) + record.size;
  bool locked_level = false;
  for (uint32_t level = 0; level < fetch.key.levels(); ++level) {
    TextureLevelStorage stored;
    if (!GetTextureLevelStorage(fetch.key, level, &stored) || stored.extent == 0 ||
        stored.extent > UINT32_MAX) {
      continue;
    }
    ranges->push_back({stored.address, uint32_t(stored.extent)});
    const uint64_t level_end = uint64_t(stored.address) + stored.extent;
    locked_level = locked_level || (stored.address < lock_end && record.address < level_end);
  }
  if (!locked_level) {
    ranges->clear();
  }
}

}  // namespace

ResolveCache::~ResolveCache() {
  Shutdown();
}

bool ResolveCache::Initialize(Device& device, FrameRing& frames, BindlessHeap& heap,
                              GuestMemory& memory, TextureCache& textures, EdramTargets& edram,
                              HostPasses& passes, PassTiming& pass_timing,
                              ResolveMemory& resolve_memory) {
  pass_timing_ = &pass_timing;
  resolve_memory_ = &resolve_memory;
  device_ = &device;
  frames_ = &frames;
  heap_ = &heap;
  memory_ = &memory;
  textures_ = &textures;
  edram_ = &edram;
  passes_ = &passes;
  // The resolve memory reports the readers of inherited pages (reach).
  resolve_memory.SetEdram(&edram);
  census_scale_ = larecomp::settings::mcla_gpu_census_scale.Get();
  subscriber_ = memory.Subscribe("resolve products");
  for (uint32_t depth = 0; depth < 2; ++depth) {
    for (uint32_t msaa = 0; msaa < 2; ++msaa) {
      const HostShaderBlob blob = ResolvePixelShader(depth != 0, msaa != 0);
      shaders_[depth][msaa] = passes.CreateShader(blob.data, blob.size, blob.name);
      if (!shaders_[depth][msaa]) {
        return false;
      }
    }
  }
  const HostShaderBlob reduce = ReducePixelShader();
  reduce_shader_ = passes.CreateShader(reduce.data, reduce.size, reduce.name);
  if (!reduce_shader_) {
    return false;
  }
  ListPrecache();
  return true;
}

void ResolveCache::ListPrecache() {
  HostPrecache& precache = passes_->precache();
  // The copy pass's variants: the ones a drive was seen to ask for, the likeliest first, then every
  // destination the conversion table has (CopyConversion, the one Execute uses; resolve_variants.h), so
  // a format added to that table is listed with no change here. A variant is (depth or colour source,
  // a source with more than one host sample, the host format of the destination): there is no sample
  // count in it, 2x, 4x and 8x sources share the one multisampled pipeline, so nothing is made for an
  // MSAA level that is not run.
  for (const resolve_variants::Variant& v : resolve_variants::ListedCopies()) {
    const uint64_t key = HostPrecache::Key(HostPrecache::kResolve, PipelineKeyOf(v));
    precache.Add(key, ResolvePipelineName(v.depth, v.msaa, v.format),
                 [this, v] { return MakePipeline(v.depth, v.msaa, v.format); });
  }
  // The reduction runs only for a reader at another scale than its product:
  // with every target at 1x there is none (0 through a reduced copy in the
  // measured drives). The render scale and the scale of the 3D scene change while the game runs
  // (the player's RENDER RES, the window's size, an upscaler mode), so the pipelines of a scale
  // other than 1x are listed whatever the scale is at the start: a live change finds them made.
  // CHECK: the start cost of the extra pipelines (resolve reduces, fractional fused depth resolve)
  // for a player at 1x with no upscaler: they build on the host precache's threads and are cached.
  for (plume::RenderFormat format : kListedReduces) {
    precache.Add(HostPrecache::Key(HostPrecache::kResolveReduce, uint32_t(format)),
                 ReducePipelineName(format),
                 [this, format] { return MakeReducePipeline(format); });
  }
  // The fused depth resolve of a fractional scale runs only at one.
  resolve_memory_->ListFractionalPrecache();
}

void ResolveCache::Shutdown() {
  cascade_schedule::atlas_ready_scale.store(0, std::memory_order_release);
  // The host builder's functions name this cache's shaders: stop it first.
  if (passes_) {
    passes_->precache().Stop();
  }
  // The GPU is idle and the heap goes next: nothing is handed back to it.
  for (auto& [key, product] : products_) {
    product->views.Drop();
    for (auto& reduced : product->reduced) {
      reduced->views.Drop();
    }
  }
  products_.clear();
  active_by_image_.clear();
  regions_.Clear();
  region_owners_.clear();
  pipelines_.clear();
  reduce_pipelines_.clear();
  reduce_shader_.reset();
  recent_ = {};
  resolve_serial_ = 0;
  inherited_ids_.clear();
  inherited_logged_.clear();
  for (auto& row : shaders_) {
    for (auto& shader : row) {
      shader.reset();
    }
  }
  device_ = nullptr;
  frames_ = nullptr;
  heap_ = nullptr;
  memory_ = nullptr;
  textures_ = nullptr;
  edram_ = nullptr;
  passes_ = nullptr;
}

void ResolveCache::BeginFrame(uint32_t slot) {
  resolve_memory_->BeginFrame(slot);
  ++frame_;
  if (frame_ % 60 == 0) {
    EvictSome();
  }
}

void ResolveCache::Fail(Failure failure, const std::string& detail) {
  ++stats_.failures[size_t(failure)];
  uint32_t& logged = failures_logged_[size_t(failure)];
  if (logged < 4) {
    ++logged;
    REXLOG_ERROR("[gpu] resolve: not copied -- {}{}{}{}", FailureName(uint32_t(failure)),
                 detail.empty() ? "" : ": ", detail,
                 logged == 4 ? " (further ones counted, not logged)" : "");
  }
}

// ---------------------------------------------------------------------------
// products
// ---------------------------------------------------------------------------

void ResolveCache::IndexRanges(Product& p) {
  for (uint32_t i = 0; i < 2; ++i) {
    if (!p.ranges[i][1]) {
      continue;
    }
    RegionIndex::Id id = regions_.Find(p.ranges[i][0], p.ranges[i][1]);
    if (id == RegionIndex::kNone) {
      id = regions_.Insert(p.ranges[i][0], p.ranges[i][1]);
    }
    if (region_owners_.size() < regions_.id_bound()) {
      region_owners_.resize(regions_.id_bound());
    }
    region_owners_[id].push_back(&p);
    p.region_ids[i] = id;
  }
}

void ResolveCache::UnindexRanges(Product& p) {
  for (RegionIndex::Id& id : p.region_ids) {
    if (id == RegionIndex::kNone) {
      continue;
    }
    if (id < region_owners_.size()) {
      std::vector<Product*>& owners = region_owners_[id];
      owners.erase(std::remove(owners.begin(), owners.end(), &p), owners.end());
      if (owners.empty()) {
        regions_.Remove(id);
      }
    }
    id = RegionIndex::kNone;
  }
}

TextureKey ResolveCache::ImageKey(const TextureKey& key) {
  TextureKey image = key;
  image.mip_page = 0;
  image.mip_max_level = 0;
  image.packed_mips = 0;
  return image;
}

void ResolveCache::Deactivate(Product& p) {
  if (!p.active) {
    return;
  }
  if (p.key.base_page == env_hold::kMapPage || p.key.base_page == env_hold::kSpecPage) {
    env_hold::g_ready_renderer.store(0, std::memory_order_release);
  }
  p.active = false;
  if (p.sun_atlas) cascade_schedule::atlas_ready_scale.store(0, std::memory_order_release);
  UnindexRanges(p);
  const auto it = active_by_image_.find(ImageKey(p.key));
  if (it != active_by_image_.end() && it->second == &p) {
    active_by_image_.erase(it);
  }
  BumpGenerations(p);
}

void ResolveCache::BumpGenerations(const Product& p) {
  // A fetch is memoized by its base page, or by its mip page when it has no
  // base (Scene::FillTextureTables): both kinds may bind this product.
  textures_->BumpProductGeneration(p.key.base_page);
  if (p.key.mip_page) {
    textures_->BumpProductGeneration(p.key.mip_page);
  }
}

void ResolveCache::DrainInvalidations() {
  if (!memory_->HasInvalidations(subscriber_)) {
    return;
  }
  drained_.clear();
  memory_->Drain(subscriber_, drained_);
  scratch_hits_.clear();
  for (const GuestMemory::Range& range : drained_) {
    regions_.ForEachOverlap(range.start, range.length, [&](RegionIndex::Id id) {
      if (id < region_owners_.size()) {
        for (Product* p : region_owners_[id]) {
          scratch_hits_.push_back(p);
        }
      }
    });
  }
  for (Product* p : scratch_hits_) {
    if (p->active) {
      // The guest wrote into what it rendered: its own bytes win (the CPU lock path can write the
      // image back so a partial write merges instead). MCLA's vinyl work area
      // is locked and distilled in place by the CPU: what it read
      // there was not the image, since memory does not hold it until the lock path writes it back.
      if (TraceVinylKey(p->key)) {
        REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} product-cpu-write-deactivate key={} ranges=[{:#010x}+{}, {:#010x}+{}]",
                    frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                    larecomp::vinyl_trace::NowMs(), p->key.Describe(), p->ranges[0][0],
                    p->ranges[0][1], p->ranges[1][0], p->ranges[1][1]);
      }
      ++stats_.deactivated_by_cpu;
      if (watch::Active() && watch::TouchesKey(p->key)) {
        watch::Log(std::format("product {} deactivated: the CPU wrote into it", p->key.Describe()));
      }
      if (cpu_writes_logged_ < 4) {
        ++cpu_writes_logged_;
        REXLOG_WARN("[gpu] resolve: the CPU wrote into the product {}; it is deactivated and the "
                    "texture is decoded from memory again -- whatever the CPU read there was not "
                    "the image (write-back on Lock){}",
                    p->key.Describe(),
                    cpu_writes_logged_ == 4 ? " (further ones counted, not logged)" : "");
      }
      Deactivate(*p);
    }
  }
}

ResolveCache::Product* ResolveCache::FindImage(const TextureKey& key) {
  const auto it = products_.find(key);
  if (it != products_.end() && it->second->active) {
    return it->second.get();
  }
  const auto image = active_by_image_.find(ImageKey(key));
  if (image == active_by_image_.end()) {
    return nullptr;
  }
  Product* candidate = image->second;
  // The fetch's levels must be among the product's, read from the same mip
  // memory (a fetch without mips reads the base alone).
  if (key.mip_max_level <= candidate->key.mip_max_level &&
      (key.mip_page == 0 || (key.mip_page == candidate->key.mip_page &&
                             key.packed_mips == candidate->key.packed_mips))) {
    ++stats_.found_by_image;
    return candidate;
  }
  return nullptr;
}

ResolveCache::Product* ResolveCache::Find(const TextureKey& key, uint32_t image_base_page) {
  ++stats_.finds;
  Product* p = FindImage(key);
  if (!p && key.base_page == 0 && key.mip_page != 0 && image_base_page != 0) {
    // The SDK dropped the base because the fetch's mips start above level 0;
    // the guest's image still has it, and so does its product's key.
    TextureKey with_base = key;
    with_base.base_page = image_base_page;
    p = FindImage(with_base);
    if (p) {
      ++stats_.found_by_image_base;
    }
  }
  if (!p) {
    return nullptr;
  }
  ++stats_.found;
  if (hud_map_held_frame_ == frame_ && p->key.base_page == hud_map_hold::kPage &&
      p->key.width == ui_map_views::kRadarExtent && p->key.height == ui_map_views::kRadarExtent) {
    ++stats_.hud_map_reads;
  }
  p->last_frame = frame_;
  for (uint32_t level = 0; level < key.levels() && level < p->coverage.size(); ++level) {
    if ((level == 0 && key.base_page == 0) || p->coverage[level].complete()) {
      continue;
    }
    ++stats_.found_incomplete;
    if (incomplete_logged_.size() < 16 && incomplete_logged_.insert(p->key).second) {
      // TODO: refresh such a level from the resolve memory before the read
      // (0 in the measured scenes).
      REXLOG_ERROR("[gpu] resolve: {} is read with level {} not wholly written since the product "
                   "was activated ({} of {} 8x8 cells); the rest is what the product held, not "
                   "what memory holds there (reported once)",
                   p->key.Describe(), level, p->coverage[level].covered,
                   p->coverage[level].cells_x * p->coverage[level].cells_y);
    }
    break;
  }
  // Reach (the cells exist only with the detector): a level the
  // fetch reads holds what an inherited resolve copied.
  for (uint32_t level = 0; level < key.levels() && level < p->inherited.size(); ++level) {
    const Product::Coverage& c = p->inherited[level];
    if ((level == 0 && key.base_page == 0) || c.covered == 0) {
      continue;
    }
    edram_->NoteReach(EdramTargets::Reach::kFetch, TextureKeyHash{}(p->key), [&] {
      return std::format("{} level {}: {} of {} 8x8 cells", p->key.Describe(), level, c.covered,
                         c.cells_x * c.cells_y);
    });
    break;
  }
  return p;
}

const ResolveCache::Product* ResolveCache::FindOverlap(uint32_t start, uint32_t length) {
  const Product* found = nullptr;
  regions_.ForEachOverlap(start, length, [&](RegionIndex::Id id) {
    if (!found && id < region_owners_.size() && !region_owners_[id].empty()) {
      found = region_owners_[id].front();
    }
  });
  return found;
}

ResolveCache::EnvProducts ResolveCache::CheckEnvProducts(Scale map_scale, bool refreshed) {
  DrainInvalidations();
  const Product* map = FindOverlap(env_hold::kMapPage << 12, 1);
  const auto valid = [](const Product* p, uint32_t page, uint32_t width,
                        uint32_t height, size_t levels, uint64_t written) {
    return p && p->active && p->texture && !p->depth_source &&
           p->layout == plume::RenderTextureLayout::SHADER_READ &&
           p->key.base_page == page && p->key.width == width && p->key.height == height &&
           p->coverage.size() == levels &&
           std::all_of(p->coverage.begin(), p->coverage.end(), [written](const auto& c) {
             return env_fallback::LevelMatches(written, c.last_write_frame,
                                               c.cells_x && c.cells_y && c.complete());
           });
  };
  // CHECK: capture a drawn and a held frame on both APIs. The held frame must
  // have the same four map levels and specular copy, with no clears or resolves.
  if (!map || !map->own_scale() || map->scale != map_scale || map->key.mip_page != env_hold::kMipPage ||
      map->coverage.empty()) return {};
  const uint64_t written = map->coverage.front().last_write_frame;
  if ((written == frame_) != refreshed ||
      !valid(map, env_hold::kMapPage, 512, 256, env_fallback::kLevels, written)) return {};
  const Product* spec = FindOverlap(env_hold::kSpecPage << 12, 1);
  return {written, valid(spec, env_hold::kSpecPage, 64, 32, 1, written)};
}

std::optional<ResolveCache::HudMapCopy> ResolveCache::DescribeHudMapCopy(const ResolveRecord& r) {
  constexpr uint32_t kUnreadable = kEventSurfaceUnreadable | kEventRectUnreadable |
      kEventPointUnreadable | kEventDestUnreadable | kEventStackUnreadable | kEventInsideEndTiling;
  if ((r.flags & kUnreadable) || !(r.flags & kEventHasDest) ||
      (r.resolve_flags & (0x2000u | 0x200u | 7u)) || r.dest_level || r.dest_slice) return {};
  const RegisterWindow pre(r.state.pre, guest::kEventWindowBegin, guest::kEventWindowBytes);
  if (!pre.DeviceDword(guest::kDevColorSurfaces)) return {};
  xreg::RB_SURFACE_INFO surface;
  surface.value = pre.Register(guest::reg::kRbSurfaceInfo);
  xreg::RB_SURFACE_INFO header_surface;
  header_surface.value = LoadBe32(r.state.surfaces[0] + 0x18);
  if (header_surface.msaa_samples != surface.msaa_samples) return {};
  xreg::RB_COLOR_INFO info;
  info.value = LoadBe32(r.state.surfaces[0] + 0x1C);
  const EdramKey source{.base_tiles = uint16_t(info.color_base | (info.color_base_bit_11 << 11)),
                        .pitch = uint16_t(surface.surface_pitch),
                        .format = uint8_t(info.color_format),
                        .samples = uint8_t(MsaaSampleCount(surface.msaa_samples))};
  if (!ui_map_views::RadarTarget(source, LoadBe32(r.state.surfaces[0] + guest::kSurfaceSizeBitsOffset))) return {};
  constexpr int32_t extent = ui_map_views::kRadarExtent;
  if (r.flags & kEventHasRect) {
    const int32_t x1 = int32_t(LoadBe32(r.src_rect + 8));
    const int32_t y1 = int32_t(LoadBe32(r.src_rect + 12));
    if (LoadBe32(r.src_rect) || LoadBe32(r.src_rect + 4) ||
        x1 < extent || x1 > 224 || y1 < extent || y1 > 224) return {};
  }
  if ((r.flags & kEventHasPoint) && (LoadBe32(r.dest_point) || LoadBe32(r.dest_point + 4))) return {};
  uint32_t words[6];
  for (uint32_t i = 0; i < 6; ++i) {
    words[i] = LoadBe32(r.dest_header + guest::kTextureFetchOffset + 4 * i);
  }
  const TextureFetch dest = ReadTextureFetch(words);
  const TextureKey& key = dest.key;
  if (!dest.is_texture || key.base_page != hud_map_hold::kPage || key.mip_page ||
      key.mip_max_level || key.width != extent || key.height != extent ||
      key.format != uint32_t(xe::TextureFormat::k_8_8_8_8) ||
      key.dimension != uint8_t(xe::DataDimension::k2DOrStacked) || key.stacked) return {};
  return HudMapCopy{key, r.resolve_flags, info.value, (dest.swizzle & 7) != 0};
}

uint64_t ResolveCache::HudMapWritten(const HudMapCopy& copy) {
  const auto it = products_.find(copy.key);
  if (it == products_.end()) return 0;
  const Product& p = *it->second;
  if (!p.active || !p.own_scale() || p.depth_source || p.coverage.size() != 1 ||
      !p.coverage[0].complete() || p.coverage[0].last_write_frame != frame_) return 0;
  ++stats_.hud_map_drawn;
  return frame_;
}

bool ResolveCache::ReplayHudMap(const HudMapCopy& copy, uint64_t written,
                               plume::RenderCommandList* list) {
  if (!list || !written || !edram_ || !device_ || !heap_ || !resolve_memory_) return false;
  DrainInvalidations();
  const auto it = products_.find(copy.key);
  if (it == products_.end()) return false;
  Product& p = *it->second;
  if (!p.texture || !p.own_scale() || p.depth_source || p.coverage.size() != 1 ||
      !p.coverage[0].complete() || p.coverage[0].last_write_frame != written ||
      p.layout != plume::RenderTextureLayout::SHADER_READ ||
      p.scale != edram_->side_scales()[SideView::kUiMap]) return false;
  const uint32_t slot = p.views.Slot(*device_, *heap_, *p.texture, p.format, 1,
                                    format::kHostSwizzleRGBA, "resolve product view");
  if (slot == kInvalidBindlessSlot) return false;

  // Scene depth and the expanded map write the same guest pages. Restore
  // the already resolved radar at its original point in the stream and run
  // the ordinary guest-memory encode so reinterpretations and locks see it.
  // CHECK: inspect an aliased held frame through a quick-map or photo transition.
  constexpr int32_t extent = ui_map_views::kRadarExtent;
  resolve_memory_->BeforeResolve(list, copy.key, 0, 0, 0, extent, extent);
  ResolveMemory::Copy encode;
  encode.key = &copy.key;
  encode.x1 = encode.y1 = extent;
  encode.mode = resolve_variants::CopyConversion(copy.key.format, false).mode;
  if (copy.swap_rb) encode.mode |= kFlagSwapRedBlue;
  encode.product_slot = slot;
  encode.resolution_scale = p.scale;
  if (!resolve_memory_->Encode(list, encode)) return false;

  const bool was_active = p.active;
  std::string why;
  if (!Activate(copy.key, p.format, p.scale, list, &why)) return false;
  if (!was_active) {
    // Activate clears the coverage of an aliased product. The texture itself
    // is still the complete image made by the last real radar resolve.
    Product::Coverage& coverage = p.coverage[0];
    std::fill(coverage.bits.begin(), coverage.bits.end(), ~uint64_t(0));
    coverage.covered = coverage.cells_x * coverage.cells_y;
  }
  hud_map_held_frame_ = frame_;
  ++stats_.hud_map_held;
  if (pass_timing_) pass_timing_->Mark(list, "HUD radar held");
  return true;
}

void ResolveCache::OnLock(const LockRecord& record,
                          const std::function<void()>& submit_recorded) {
  // A CPU write since the resolve already took the range from the products.
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kLock);
  DrainInvalidations();
  ++stats_.locks;
  lock_hits_.clear();
  regions_.ForEachOverlap(record.address, record.size, [&](RegionIndex::Id id) {
    if (id >= region_owners_.size()) {
      return;
    }
    for (Product* p : region_owners_[id]) {
      if (p->active && std::find(lock_hits_.begin(), lock_hits_.end(), p) == lock_hits_.end()) {
        lock_hits_.push_back(p);
      }
    }
  });
  if (!lock_hits_.empty()) {
    ++stats_.locks_on_products;
  }
  // The pages of the range, not the products: a level the CPU locks after it
  // distilled the one before (MCLA's vinyl compressor) still has its bytes in
  // the resolve memory when its product is gone, and a product reactivated
  // over another's bytes owes guest memory only what the resolves wrote.
  const auto t0 = Clock::now();
  std::vector<ResolveMemory::AddressRange> read_ahead;
  bool trace_lock = false;
  TextureKey trace_lock_key;
  bool trace_lock_key_valid = false;
  if (larecomp::vinyl_trace::Enabled()) {
    const uint8_t* header =
        memory_->Read(GuestMemory::ToPhysical(record.resource) + guest::kTextureFetchOffset, 24);
    if (header) {
      uint32_t d[6];
      for (uint32_t i = 0; i < 6; ++i) {
        d[i] = LoadBe32(header + 4 * i);
      }
      const TextureFetch fetch = ReadTextureFetch(d);
      if (fetch.is_texture) {
        trace_lock_key = fetch.key;
        trace_lock_key_valid = true;
        if (fetch.key.width <= 1024 && fetch.key.height <= 1024 &&
            (fetch.key.width % 256 == 0 || fetch.key.height % 256 == 0)) {
          larecomp::vinyl_trace::Key k{};
          k.base_page = fetch.key.base_page;
          k.mip_page = fetch.key.mip_page;
          k.width = fetch.key.width;
          k.height = fetch.key.height;
          k.format = fetch.key.format;
          k.mip_max_level = fetch.key.mip_max_level;
          k.dimension = fetch.key.dimension;
          k.tiled = fetch.key.tiled;
          k.endian = fetch.key.endian;
          k.packed_mips = fetch.key.packed_mips;
          larecomp::vinyl_trace::Register(k);
        }
      }
    }
    trace_lock = true;
    REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} lock-begin addr={:#010x}+{} level={} resource={:#010x} key={} vinyl={}",
                frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                larecomp::vinyl_trace::NowMs(), record.address, record.size, record.level,
                record.resource, trace_lock_key_valid ? trace_lock_key.Describe() : std::string("?"),
                trace_lock_key_valid && TraceVinylKey(trace_lock_key) ? 1 : 0);
  }
  {
    const cpu_timing::Scope layout_timed(cpu_timing::Section::kLockLayout);
    LockReadAheadRanges(*memory_, record, &read_ahead);
  }
  const int64_t pages =
      resolve_memory_->WriteBack(record.address, record.size, submit_recorded, &read_ahead);
  if (trace_lock) {
    REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} lock-end addr={:#010x}+{} level={} pages={} vinyl={}",
                frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                larecomp::vinyl_trace::NowMs(), record.address, record.size, record.level, pages,
                trace_lock_key_valid && TraceVinylKey(trace_lock_key) ? 1 : 0);
  }
  const uint64_t ns = uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
  const uint64_t id = uint64_t(record.address) << 32 | record.size;
  if (locks_logged_.size() < 32 && locks_logged_.insert(id).second) {
    std::string what = "nothing newer than guest memory";
    if (pages > 0) {
      what = std::format("{} page(s) written back from the resolve memory", pages);
    } else if (pages < 0) {
      what = "the write-back failed";
    }
    REXLOG_INFO("[gpu] lock: {:#010x} +{} (level {}, resource {:#010x}{}{}): {}", record.address,
                record.size, record.level, record.resource, lock_hits_.empty() ? "" : ", ",
                lock_hits_.empty() ? std::string() : lock_hits_.front()->key.Describe(), what);
  }
  if (pages < 0) {
    ++stats_.write_back_failures;
    return;
  }
  if (pages == 0) {
    return;
  }
  ++stats_.locks_written_back;
  stats_.pages_written_back += uint64_t(pages);
  stats_.write_back_ns += ns;
  stats_.write_back_max_ns = std::max(stats_.write_back_max_ns, ns);
  ++write_back_serial_;
  if (write_back_logged_ < 8) {
    ++write_back_logged_;
    REXLOG_INFO("[gpu] lock write-back: {:#010x} +{}: {} page(s) in {:.2f} ms{}", record.address,
                record.size, pages, double(ns) / 1e6,
                write_back_logged_ == 8 ? " (further ones counted, not logged)" : "");
  }
  if (larecomp::settings::mcla_gpu_lock_dump.Get()) {
    // What the CPU reads now: every level of the locked texture (an 8888 one)
    // whose storage the lock covers, decoded from guest memory. The key comes
    // from the resource's own header: the product may be gone already (the
    // vinyl's levels after the first).
    const uint8_t* header =
        memory_->Read(GuestMemory::ToPhysical(record.resource) + guest::kTextureFetchOffset, 24);
    TextureFetch fetch;
    if (header) {
      uint32_t d[6];
      for (uint32_t i = 0; i < 6; ++i) {
        d[i] = LoadBe32(header + 4 * i);
      }
      fetch = ReadTextureFetch(d);
    }
    const TextureKey& key = fetch.key;
    if (fetch.is_texture && key.format == uint8_t(xe::TextureFormat::k_8_8_8_8)) {
      for (uint32_t level = 0; level < key.levels(); ++level) {
        TextureLevelStorage stored;
        if (!GetTextureLevelStorage(key, level, &stored) ||
            stored.address >= uint64_t(record.address) + record.size ||
            uint64_t(stored.address) + stored.extent <= record.address) {
          continue;
        }
        texture_decode::Request r = stored.request;
        r.source.data = memory_->Read(stored.address, uint32_t(stored.extent));
        r.source.readable = stored.extent;
        if (!r.source.data) {
          continue;
        }
        const uint32_t pitch = r.width_blocks * 4;
        dump_scratch_.assign(size_t(pitch) * r.height_blocks, 0);
        if (texture_decode::Decode(r, dump_scratch_.data(), pitch)) {
          DumpLevelTga(write_back_serial_, key, level, r.width, r.height, dump_scratch_.data(),
                       pitch);
        }
      }
    }
  }
}

void ResolveCache::DrainInherited() {
  if (!edram_ || !edram_->has_inherited_resolves()) {
    return;
  }
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kResolveEdram);
  edram_->TakeInheritedResolves(&inherited_ids_);
  // A copy split over tiles comes back once per tile.
  std::sort(inherited_ids_.begin(), inherited_ids_.end());
  inherited_ids_.erase(std::unique(inherited_ids_.begin(), inherited_ids_.end()),
                       inherited_ids_.end());
  for (const uint32_t id : inherited_ids_) {
    const RecentResolve& r = recent_[id % kRecentResolves];
    if (r.id != id) {
      if (!recent_lost_logged_) {
        recent_lost_logged_ = true;
        REXLOG_ERROR("[gpu] resolve: inherited copy number {} left the last {} copies before the "
                     "EDRAM map answered; what it wrote is not marked (reported "
                     "once)",
                     id, kRecentResolves);
      }
      continue;
    }
    const auto it = products_.find(r.key);
    if (it != products_.end() && r.level < it->second->inherited.size()) {
      Product& p = *it->second;
      UpdateInheritedCells(p.inherited[r.level], std::max(uint32_t(r.key.width) >> r.level, 1u),
                           std::max(uint32_t(r.key.height) >> r.level, 1u), r.x0, r.y0, r.x1,
                           r.y1, true);
      // Fetches of it bind again, through Find's check.
      BumpGenerations(p);
    }
    resolve_memory_->MarkInherited(r.key, r.level, r.x0, r.y0, r.x1, r.y1);
    if (inherited_logged_.size() < 16 && inherited_logged_.insert(r.key).second) {
      REXLOG_INFO("[gpu] resolve: {} level {} ({}, {})-({}, {}) holds bytes copied from EDRAM "
                  "tiles another identity wrote; its readers are reported (logged "
                  "once per destination)",
                  r.key.Describe(), r.level, r.x0, r.y0, r.x1, r.y1);
    }
  }
}

void ResolveCache::TransitionProduct(plume::RenderCommandList* list, Product& p,
                                     plume::RenderTextureLayout layout) {
  if (p.layout == layout) {
    return;
  }
  // Read by the graphics passes and by the resolve memory's encode (compute).
  const plume::RenderBarrierStages stages =
      layout == plume::RenderTextureLayout::SHADER_READ
          ? plume::RenderBarrierStages(plume::RenderBarrierStage::GRAPHICS |
                                       plume::RenderBarrierStage::COMPUTE)
          : plume::RenderBarrierStages(plume::RenderBarrierStage::GRAPHICS);
  list->barriers(stages, plume::RenderTextureBarrier(p.texture.get(), layout));
  p.layout = layout;
}

ResolveCache::Product* ResolveCache::Activate(const TextureKey& key, plume::RenderFormat format,
                                              Scale scale, plume::RenderCommandList* list,
                                              std::string* why) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kResolveActivate);
  auto it = products_.find(key);
  Product* p = it != products_.end() ? it->second.get() : nullptr;
  if (p && p->scale != scale) {
    // A resolve from a target of another scale: the product is
    // made again at this one. The encodes still waiting (any may read it)
    // are recorded first; its objects die after the frames that use them.
    resolve_memory_->Flush(list, ResolveMemory::FlushReason::kRemake);
    if (watch::Active() && watch::TouchesKey(key)) {
      watch::Log(std::format("product {} made again: {}x -> {}x", key.Describe(), p->scale, scale));
    }
    Deactivate(*p);
    ReleaseReduced(*p);
    p->views.Release(*frames_, *heap_);
    for (auto& framebuffer : p->level_framebuffers) {
      frames_->Retire(std::move(framebuffer));
    }
    for (auto& view : p->level_views) {
      frames_->Retire(std::move(view));
    }
    frames_->Retire(std::move(p->texture));
    products_.erase(it);
    p = nullptr;
    ++stats_.remade_for_scale;
  }
  if (!p) {
    plume::RenderTextureDesc desc = plume::RenderTextureDesc::Texture2D(
        scale.Edge(key.width), scale.Edge(key.height), key.levels(), format,
        plume::RenderTextureFlag::RENDER_TARGET);
    if (device_->TextureBlocked(desc)) {
      // Not made lately for want of room, and nothing was freed since: the
      // device does not ask the driver again (Device::kBackoffFrames), nor does this.
      *why = std::format("{} {}x{} with {} levels, not tried again yet",
                         format::PlumeFormatName(format), scale.Edge(key.width),
                         scale.Edge(key.height), key.levels());
      return nullptr;
    }
    auto product = std::make_unique<Product>();
    product->key = key;
    product->format = format;
    product->scale = scale;
    if (!AllocateProductImages(*product, desc, why)) return nullptr;
    {
      const cpu_timing::Scope layout_timed(cpu_timing::Section::kResolveLayout);
      TextureGuestRanges(key, product->ranges);
    }
    // Every level cleared before anything reads or writes it: a render target
    // from an unzeroed heap must be (D3D12 debug layer id 1422), and memory the
    // guest never wrote reads as zeros here.
    TransitionProduct(list, *product, plume::RenderTextureLayout::COLOR_WRITE);
    for (uint32_t level = 0; level < key.levels(); ++level) {
      plume::RenderFramebuffer* framebuffer = LevelFramebuffer(*product, level);
      if (!framebuffer) {
        list->setFramebuffer(nullptr);
        *why = std::format("framebuffer of level {}", level);
        return nullptr;
      }
      list->setFramebuffer(framebuffer);
      list->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
    }
    list->setFramebuffer(nullptr);
    ++stats_.created;
    // What the map holds, not the object just made (cache_insert.h).
    p = cache_insert::Held(products_, key, std::move(product));
  }
  p->last_frame = frame_;
  if (!p->active) {
    // A new activation: nothing of it written yet.
    for (Product::Coverage& c : p->coverage) {
      std::fill(c.bits.begin(), c.bits.end(), 0);
      c.covered = 0;
    }
    // Versioned in time: whatever product covers these bytes with another key
    // is what the guest had there before this resolve.
    scratch_hits_.clear();
    for (const auto& r : p->ranges) {
      if (!r[1]) {
        continue;
      }
      regions_.ForEachOverlap(r[0], r[1], [&](RegionIndex::Id id) {
        if (id < region_owners_.size()) {
          for (Product* other : region_owners_[id]) {
            if (other != p) {
              scratch_hits_.push_back(other);
            }
          }
        }
      });
    }
    const bool watched = watch::Active();
    for (Product* other : scratch_hits_) {
      if (other->active) {
        ++stats_.deactivated_by_overlap;
        if (watched && (watch::TouchesKey(other->key) || watch::TouchesKey(key))) {
          watch::Log(std::format("product {} deactivated: its memory overlaps {}, activated now",
                                 other->key.Describe(), key.Describe()));
          watch::MaybeCapture(watch::Moment::kDeactivatedByOverlap);
        }
        Deactivate(*other);
      }
    }
    if (watched && watch::TouchesKey(key)) {
      watch::Log(std::format("product {} activated at {}x", key.Describe(), p->scale));
    }
    if (TraceVinylKey(p->key)) {
      REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} product-activate key={} scale={} ranges=[{:#010x}+{}, {:#010x}+{}]",
                  frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                  larecomp::vinyl_trace::NowMs(), p->key.Describe(), p->scale, p->ranges[0][0],
                  p->ranges[0][1], p->ranges[1][0], p->ranges[1][1]);
    }
    p->active = true;
    IndexRanges(*p);
    active_by_image_[ImageKey(p->key)] = p;
    // A CPU write into these bytes from now on deactivates the product.
    {
      const cpu_timing::Scope arm_timed(cpu_timing::Section::kResolveArm);
      for (const auto& r : p->ranges) {
        if (r[1]) {
          memory_->Arm(r[0], r[1]);
        }
      }
    }
    ++stats_.activated;
    BumpGenerations(*p);
  }
  return p;
}

plume::RenderPipeline* ResolveCache::Pipeline(bool depth, bool msaa, plume::RenderFormat format) {
  const uint32_t key = PipelineKeyOf(depth, msaa, format);
  auto it = pipelines_.find(key);
  if (it != pipelines_.end()) {
    return it->second.get();
  }
  // Made ahead when listed; a variant nobody listed is made here.
  std::unique_ptr<plume::RenderPipeline> pipeline = passes_->precache().Acquire(
      HostPrecache::Key(HostPrecache::kResolve, key), ResolvePipelineName(depth, msaa, format),
      [&] { return MakePipeline(depth, msaa, format); });
  plume::RenderPipeline* raw = pipeline.get();
  pipelines_.emplace(key, std::move(pipeline));
  return raw;
}

std::unique_ptr<plume::RenderPipeline> ResolveCache::MakePipeline(bool depth, bool msaa,
                                                                  plume::RenderFormat format) {
  const std::string name = ResolvePipelineName(depth, msaa, format);
  return passes_->CreatePipeline(*shaders_[depth][msaa], format, name.c_str());
}

plume::RenderPipeline* ResolveCache::ReducePipeline(plume::RenderFormat format) {
  const uint32_t key = uint32_t(format);
  auto it = reduce_pipelines_.find(key);
  if (it != reduce_pipelines_.end()) {
    return it->second.get();
  }
  std::unique_ptr<plume::RenderPipeline> pipeline = passes_->precache().Acquire(
      HostPrecache::Key(HostPrecache::kResolveReduce, key), ReducePipelineName(format),
      [&] { return MakeReducePipeline(format); });
  plume::RenderPipeline* raw = pipeline.get();
  if (raw) {
    reduce_pipelines_.emplace(key, std::move(pipeline));
  }
  return raw;
}

std::unique_ptr<plume::RenderPipeline> ResolveCache::MakeReducePipeline(
    plume::RenderFormat format) {
  const std::string name = ReducePipelineName(format);
  return passes_->CreatePipeline(*reduce_shader_, format, name.c_str());
}

void ResolveCache::ReleaseReduced(Product& product) {
  for (auto& reduced : product.reduced) {
    reduced->views.Release(*frames_, *heap_);
    passes_->ReleaseImage(reduced->image);
  }
  product.reduced.clear();
}

// hlsl/reduce_ps.hlsl ReducePush.
struct ReducePush {
  uint32_t source;
  uint32_t num;
  uint32_t den;
  uint32_t centre;
};

bool ResolveCache::DownsampleColorByTwo(plume::RenderCommandList* list, const HostImage& source,
                                        HostImage& destination) {
  plume::RenderPipeline* pipeline = ReducePipeline(source.format);
  if (!pipeline || !passes_->EnsureImage(destination, source.width / 2, source.height / 2,
                                         source.format, "temporal half-size scene colour")) {
    return false;
  }
  const ReducePush push{source.slot, 2, 1, 0};
  pass_timing_->Mark(list, "temporal half-size scene colour");
  passes_->DrawInto(list, destination, pipeline, &push, sizeof(push));
  pass_timing_->Mark(list, "after temporal half-size scene colour");
  return true;
}

uint32_t ResolveCache::ReducedSlot(Product& product, Scale scale, uint32_t levels,
                                   uint16_t host_swizzle, plume::RenderCommandList* list,
                                   bool* recorded, std::string* why) {
  *recorded = false;
  if (levels > 1) {
    if (reduced_levels_logged_.size() < 16 && reduced_levels_logged_.insert(product.key).second) {
      REXLOG_ERROR("[gpu] resolve: {} ({}x) is read with {} levels by a draw at {}x; only level 0 "
                   "is reduced (TODO), the fetch binds null (logged once per product)",
                   product.key.Describe(), product.scale, levels, scale);
    }
    *why = std::format("{} levels read at {}x of a {}x product", levels, scale, product.scale);
    return kInvalidBindlessSlot;
  }
  if (scale.none() || (product.scale < scale && !product.depth_source)) {
    // Colour is enlarged by the reader's own filter (TextureCache::Bind2D).
    *why = std::format("a {}x product read at {}x", product.scale, scale);
    return kInvalidBindlessSlot;
  }
  Product::Reduced* reduced = nullptr;
  for (auto& candidate : product.reduced) {
    if (candidate->scale == scale) {
      reduced = candidate.get();
      break;
    }
  }
  if (!reduced) {
    product.reduced.push_back(std::make_unique<Product::Reduced>());
    reduced = product.reduced.back().get();
    reduced->scale = scale;
  }
  if (!reduced->image.texture || reduced->made_from != product.writes) {
    const uint32_t width = scale.Edge(product.key.width);
    const uint32_t height = scale.Edge(product.key.height);
    if (!reduced->image.texture) {
      ++stats_.reduced_created;
      // The census of the reads across scales: each product and scale once.
      REXLOG_INFO("[gpu] resolve: {} ({}x) is read by a draw at {}x: through a copy {} to it "
                  "({}x{}, {})",
                  product.key.Describe(), product.scale, scale,
                  product.scale > scale ? "reduced" : "enlarged", width, height,
                  product.depth_source ? "the texel at each block's centre, a depth source"
                                       : "the mean of each block by area");
    }
    if (!passes_->EnsureImage(reduced->image, width, height, product.format,
                              "resolve product reduced")) {
      *why = std::format("{} {}x{}", format::PlumeFormatName(product.format), width, height);
      return kInvalidBindlessSlot;
    }
    plume::RenderPipeline* pipeline = ReducePipeline(product.format);
    const uint32_t source =
        product.views.Slot(*device_, *heap_, *product.texture, product.format,
                           product.key.levels(), format::kHostSwizzleRGBA, "resolve product view");
    if (!pipeline || source == kInvalidBindlessSlot) {
      *why = pipeline ? "no view of the product" : "no pipeline for the reduction";
      return kInvalidBindlessSlot;
    }
    TransitionProduct(list, product, plume::RenderTextureLayout::SHADER_READ);
    if (pass_timing_ && pass_timing_->records_labels()) {
      pass_timing_->Mark(list, std::format("resolve product reduced {}x -> {}x {}x{}", product.scale,
                                           scale, product.key.width, product.key.height));
    }
    const ReducePush push{source, product.scale.n, scale.n, product.depth_source ? 1u : 0u};
    passes_->DrawInto(list, reduced->image, pipeline, &push, sizeof(push));
    reduced->made_from = product.writes;
    *recorded = true;
    ++stats_.reduced_made;
  }
  return reduced->views.Slot(*device_, *heap_, *reduced->image.texture, product.format, 1,
                             host_swizzle, "resolve product reduced view");
}

// ---------------------------------------------------------------------------
// execution
// ---------------------------------------------------------------------------

ResolveCache::Summary ResolveCache::Execute(const ResolveRecord& r,
                                            plume::RenderCommandList* list, bool float_scene,
                                            bool capture_hdr, CaptureWrite* capture) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kResolveCall);
  Summary summary;
  ++stats_.resolves;
  if (!list) {
    Fail(Failure::kDeviceLost, "");
    return summary;
  }
  if (r.flags & (kEventSurfaceUnreadable | kEventStackUnreadable)) {
    Fail(Failure::kUnreadable, std::format("event flags {:#x}", r.flags));
    return summary;
  }
  const uint32_t flags = r.resolve_flags;
  const uint32_t source = flags & 7;
  const bool depth_source = source == 4;
  const bool copy = (flags & 0x2000) == 0;
  const RegisterWindow pre(r.state.pre, guest::kEventWindowBegin, guest::kEventWindowBytes);
  const uint32_t surfaces[guest::kSurfaceCount] = {
      pre.DeviceDword(guest::kDevColorSurfaces), pre.DeviceDword(guest::kDevColorSurfaces + 4),
      pre.DeviceDword(guest::kDevColorSurfaces + 8),
      pre.DeviceDword(guest::kDevColorSurfaces + 12), pre.DeviceDword(guest::kDevDepthSurface)};
  const auto header_dword = [&](uint32_t surface, uint32_t offset) {
    return LoadBe32(r.state.surfaces[surface] + offset);
  };
  // The image size that classifies a target this call makes (one no draw made
  // yet), as for a draw (EdramTargets::ScaleOf, EventImageSizeBits); with no
  // surface bound, the call's own rectangle (`width` x `height`).
  const auto declared_size = [&](uint32_t width, uint32_t height) {
    return EventImageSizeBits(pre, surfaces, r.state, SizeBitsOf(width, height));
  };
  // The EDRAM identity of a surface slot. Pitch and samples: the device's
  // RB_SURFACE_INFO (dev+10368) for every source -- the copy reads the
  // registers the call flushes, and SetRenderTarget(0) writes that one from
  // RT0's header +0x18, SetDepthStencilSurface from the depth's only while no
  // RT0 is bound (sub_824165E0). The source's own +0x18 is the pitch it was
  // made with, which a depth surface shared between passes does not keep;
  // Resolve (sub_82420BA8) reads it only for the default sample select
  // (*header_samples). Base and format: the bound surface's header +0x1C,
  // which SetRenderTarget/SetDepthStencilSurface copy into
  // RB_COLOR*_INFO/RB_DEPTH_INFO; with no surface bound there, those registers.
  const auto info_register = [](uint32_t surface) -> uint32_t {
    if (surface == 4) return guest::reg::kRbDepthInfo;
    return surface == 0 ? guest::reg::kRbColorInfo : guest::reg::kRbColor1Info + surface - 1;
  };
  // The declared size of the surface the call's targets are bound through (what a draw into them
  // classifies by); 0 with no surface bound, where the call's own rectangle tells no pass.
  const uint32_t bound_size =
      (surfaces[0] || surfaces[4]) ? EventImageSizeBits(pre, surfaces, r.state, 0) : 0;
  const auto key_of = [&](uint32_t surface, EdramKey* key, uint32_t* format, int32_t* exp_bias,
                          uint32_t* header_samples = nullptr) {
    const bool bound = surfaces[surface] != 0;
    if (!bound) {
      ++stats_.from_registers;
    }
    const auto header_or_register = [&](uint32_t offset, uint32_t reg) {
      return bound ? header_dword(surface, offset) : pre.Register(reg);
    };
    xreg::RB_SURFACE_INFO surface_info;
    surface_info.value = pre.Register(guest::reg::kRbSurfaceInfo);
    key->pitch = uint16_t(surface_info.surface_pitch);
    key->samples = uint8_t(MsaaSampleCount(surface_info.msaa_samples));
    xreg::RB_SURFACE_INFO own;
    own.value = header_or_register(0x18, guest::reg::kRbSurfaceInfo);
    const bool other_pitch = own.surface_pitch != surface_info.surface_pitch ||
                             own.msaa_samples != surface_info.msaa_samples;
    if (header_samples) {
      *header_samples = MsaaSampleCount(own.msaa_samples);
    }
    if (surface == 4) {
      xreg::RB_DEPTH_INFO depth_info;
      depth_info.value = header_or_register(0x1C, info_register(surface));
      key->base_tiles = uint16_t(depth_info.depth_base | (depth_info.depth_base_bit_11 << 11));
      key->depth = 1;
      key->format = uint8_t(depth_info.depth_format);
      *exp_bias = 0;
      // The scene's depth or the UI's (EdramTargets::DepthLayer): by the frame's phase, not by
      // the colour bound beside it, which a copy of the depth need not be the scene's (the main
      // view's depth is copied before the anchor draw, the UI's after it). Or another pass's use of
      // a side view's depth (the night shadow's, which clears it after its resolve): by the size of
      // the surface it is bound through, as the draws and the clears of that pass make it.
      key->reserved = edram_->DepthLayer(*key, nullptr, bound_size);
    } else {
      xreg::RB_COLOR_INFO color_info;
      color_info.value = header_or_register(0x1C, info_register(surface));
      key->base_tiles = uint16_t(color_info.color_base | (color_info.color_base_bit_11 << 11));
      key->depth = 0;
      key->format = uint8_t(FoldColorFormat(uint32_t(color_info.color_format)));
      *exp_bias = color_info.color_exp_bias;
    }
    *format = key->format;
    if (other_pitch) {
      ++stats_.other_pitch;
      const uint64_t id = uint64_t(surface) | uint64_t(key->base_tiles) << 4 |
                          uint64_t(key->format) << 16 | uint64_t(own.surface_pitch) << 24 |
                          uint64_t(own.msaa_samples) << 38 | uint64_t(key->pitch) << 40 |
                          uint64_t(surface_info.msaa_samples) << 54;
      if (other_pitch_logged_.size() < 16 && other_pitch_logged_.insert(id).second) {
        const char* name = surface == 4 ? format::DepthTargetFormat(key->format).guest_name
                                        : format::ColorTargetFormat(key->format).guest_name;
        REXLOG_INFO(
            "[gpu] resolve: source {} ({}@{}) was made at pitch {} {}x and is read at the "
            "device's pitch {} {}x",
            surface == 4 ? "depth" : std::format("colour {}", surface), name, key->base_tiles,
            uint32_t(own.surface_pitch), MsaaSampleCount(own.msaa_samples), key->pitch,
            key->samples);
      }
    }
  };

  // The rectangle: the guest's, or the destination level's whole extent.
  TextureFetch dest;
  bool have_dest = false;
  if ((r.flags & kEventHasDest) && !(r.flags & kEventDestUnreadable)) {
    uint32_t d[6];
    for (uint32_t i = 0; i < 6; ++i) {
      d[i] = LoadBe32(r.dest_header + guest::kTextureFetchOffset + 4 * i);
    }
    dest = ReadTextureFetch(d);
    have_dest = dest.is_texture;
  }
  const uint32_t level = r.dest_level;
  const uint32_t level_width = have_dest ? std::max(uint32_t(dest.key.width) >> level, 1u) : 0;
  const uint32_t level_height = have_dest ? std::max(uint32_t(dest.key.height) >> level, 1u) : 0;
  int32_t x0 = 0, y0 = 0, x1 = int32_t(level_width), y1 = int32_t(level_height);
  if (r.flags & kEventHasRect) {
    x0 = int32_t(LoadBe32(r.src_rect + 0));
    y0 = int32_t(LoadBe32(r.src_rect + 4));
    x1 = int32_t(LoadBe32(r.src_rect + 8));
    y1 = int32_t(LoadBe32(r.src_rect + 12));
  } else if (!have_dest) {
    Fail(Failure::kUnreadable, "no rectangle and no destination to size it");
    return summary;
  }
  int32_t px = 0, py = 0;
  if (r.flags & kEventHasPoint) {
    px = int32_t(LoadBe32(r.dest_point + 0));
    py = int32_t(LoadBe32(r.dest_point + 4));
  }
  // The hardware's 8x8 granularity (Xenia; the IDB rounds x1/y1 up itself).
  const int32_t ax0 = std::max(FloorTo8(x0), 0);
  const int32_t ay0 = std::max(FloorTo8(y0), 0);
  const int32_t ax1 = (x1 + 7) & ~7;
  const int32_t ay1 = (y1 + 7) & ~7;

  if (copy) {
    do {
      if (source > 4) {
        Fail(Failure::kNoSource, std::format("source {}", source));
        break;
      }
      if (!have_dest) {
        Fail(Failure::kUnreadable, "destination texture header");
        break;
      }
      const TextureKey& key = dest.key;
      if (key.dimension != uint8_t(xe::DataDimension::k2DOrStacked) || key.stacked ||
          r.dest_slice != 0 || level > key.mip_max_level) {
        Fail(Failure::kDestination,
             std::format("{}: dimension {}, stacked {}, slice {}, level {}",
                         key.Describe(), key.dimension, key.stacked, r.dest_slice, level));
        break;
      }
      const bool vinyl_dest = TraceVinylKey(key);
      if (vinyl_dest) {
        REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} resolve key={} level={} rect=({},{})-({},{}) caller={:#010x}",
                    frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                    larecomp::vinyl_trace::NowMs(), key.Describe(), level, x0, y0, x1, y1,
                    r.caller);
      }
      EdramKey src_key;
      uint32_t src_format = 0;
      int32_t src_bias = 0;
      uint32_t src_header_samples = 1;
      key_of(source, &src_key, &src_format, &src_bias, &src_header_samples);
      if (vinyl_dest) {
        REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} resolve-src key={} level={} src={} "
                    "src_format={} flags={:#x} src_window=({},{})-({},{}) level_wh={}x{}",
                    frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                    larecomp::vinyl_trace::NowMs(), key.Describe(), level,
                    DescribeEdramKey(src_key), src_format, flags, x0, y0, x1, y1, level_width,
                    level_height);
      }
      // The conversion: what the destination's fetch reads.
      // (resolve_variants.h: the same table lists the pipelines at the start.)
      const resolve_variants::Conversion conversion =
          resolve_variants::CopyConversion(key.format, depth_source);
      uint32_t mode = conversion.mode;
      if (conversion.dest_float24) {
        mode |= uint32_t(kFlagDestFloat24);
      }
      const format::TextureHostFormat host = format::TextureHost(key.format);
      if (mode == kModeCount || host.status != format::Status::kOk) {
        Fail(Failure::kConversion, std::format("{} from {} format {}", key.Describe(),
                                               depth_source ? "depth" : "colour", src_format));
        break;
      }
      uint32_t full_mode = mode;
      if (!depth_source) {
        // copy_dest_swap: the destination's swizzle does not start with X (IDB).
        if ((dest.swizzle & 7) != 0) {
          full_mode |= kFlagSwapRedBlue;
        }
        if (src_format == 1) {
          full_mode |= kFlagGammaSource;  // k_8_8_8_8_GAMMA, kept linear on the host
        }
        // The colour formats whose clamp floor is 0 (max(NaN, 0) = 0) and whose host target is
        // float, so the ones that can hold a NaN the guest's render target would have stored as
        // 0: k_8_8_8_8_GAMMA, and k_2_10_10_10_FLOAT with its _AS_16_16_16_16 variant folded
        // into it. (k_16_16_16_16_FLOAT floors at -65504 and k_32_FLOAT is not clamped: left as
        // they were.)
        if (src_format == 1 || src_format == 3) {
          full_mode |= kFlagSourceNanToZero;
        }
        // The 7e3 target's range: 0 to 31.875 on the console, up to 65504 in the host's float16.
        // Not for a frame that can carry HDR's float scene: its tone map (hdr_tonemap.h) exists to
        // show what the neon signs, the headlights and the sun have above the console's white, so
        // it keeps what the host holds. That is the frame's float scene, not the swap chain: with
        // HDR output but FXAA or SMAA on (the float scene is off while they run) or no variant
        // pack, the 8-bit picture is the one shown, and it is clamped like the SDR one.
        // Blends the game draws after the overshoot (the fog quad, particles) were made against
        // the unclamped colour; the clamp is only here, at the resolve, so a pool core can stay a
        // little brighter than the console's (the console clamps every write). Small, left.
        if (src_format == 3 && larecomp::settings::mcla_gpu_resolve_7e3_ceiling.Get() && !float_scene) {
          full_mode |= kFlagSourceCeiling7e3;
        }
      } else if (src_format == uint32_t(xe::DepthRenderTargetFormat::kD24FS8)) {
        full_mode |= kFlagSourceFloat24;
      }

      // Samples: bits 4-6 of the flags, 0 = by the MSAA of the source
      // surface's own header (IDB: 1x k0, 2x k01, 4x k0123), else the value
      // - 1; Xenia's sanitizing by the MSAA the copy reads; guest -> host
      // order (2x: guest 0 is host 1; 4x: guest s is host
      // ((s & 1) << 1) | (s >> 1)).
      const uint32_t samples = src_key.samples;
      uint32_t select = (flags >> 4) & 7;
      if (select == 0) {
        select = src_header_samples >= 4 ? 6 : (src_header_samples >= 2 ? 4 : 0);
      } else {
        select -= 1;
      }
      if (samples >= 4) {
        select = std::min(select, 6u);
        if (depth_source) {
          if (select == 4 || select == 6) select = 0;
          if (select == 5) select = 2;
        }
      } else if (samples >= 2) {
        if (select == 2) select = 0;
        else if (select == 3) select = 1;
        else if (select > 4) select = 4;
        if (depth_source && select == 4) select = 0;
      } else {
        select = 0;
      }
      // The guest samples the copy reads (host order chosen once the source
      // target, and so its host samples, is known).
      uint32_t guest_samples[4] = {};
      uint32_t guest_count = 1;
      if (select <= 3) {
        guest_samples[0] = select;
      } else if (select == 4) {
        guest_samples[0] = 0;
        guest_samples[1] = 1;
        guest_count = 2;
      } else if (select == 5) {
        guest_samples[0] = 2;
        guest_samples[1] = 3;
        guest_count = 2;
      } else {
        for (uint32_t s = 0; s < 4; ++s) guest_samples[s] = s;
        guest_count = 4;
      }

      // Destination rectangle in the level: source - (x0, y0) + point.
      const int32_t dx = px - x0, dy = py - y0;
      if ((dx & 31) != 0 || (dy & 31) != 0) {
        ++stats_.misaligned;
        if (stats_.misaligned == 1) {
          REXLOG_WARN("[gpu] resolve: destination offset ({}, {}) is not whole 32x32 tiles; "
                      "copied as a plain offset (the console's tiled addressing would scatter "
                      "it; reported once)",
                      dx, dy);
        }
      }
      // Source columns stop at the target's pitch (its width on the host): the
      // pass never loads outside the texture.
      const int32_t sx1 = std::min(ax1, int32_t(src_key.pitch));
      const int32_t tx0 = std::max(ax0 + dx, 0);
      const int32_t ty0 = std::max(ay0 + dy, 0);
      const int32_t tx1 = std::min(sx1 + dx, int32_t(level_width));
      const int32_t ty1 = std::min(ay1 + dy, int32_t(level_height));
      if (tx1 <= tx0 || ty1 <= ty0) {
        break;  // nothing lands in the level
      }
      if (tx0 > 0 || ty0 > 0 || tx1 < int32_t(level_width) || ty1 < int32_t(level_height)) {
        ++stats_.partial;
      }

      // The source target, at least as tall as the copy reads.
      const uint32_t ghost_interval = larecomp::settings::mcla_gpu_ghost_log_interval.Get();
      const bool ghost_sample = ghost_interval != 0 && frame_ % ghost_interval == 0 &&
                                key.width == 1280 && key.height == 720 && tx0 == 0 && tx1 == 1280;
      const EdramTargets::Target* prior_src = ghost_sample ? edram_->Find(src_key) : nullptr;
      const uint32_t prior_generation = prior_src ? prior_src->generation : 0;
      const uint32_t prior_height = prior_src ? prior_src->height : 0;
      const void* prior_texture = prior_src ? prior_src->texture.get() : nullptr;
      bool unset = false;
      const uint32_t src_size = declared_size(uint32_t(tx1 - dx), uint32_t(ty1 - dy));
      EdramTargets::Target* src = edram_->Get(src_key, uint32_t(ty1 - dy),
                                              edram_->ScaleOf(src_key, src_size), src_size, list,
                                              &unset);
      if (!src) {
        Fail(Failure::kSourceFormat, std::format("{} format {} at tile {} pitch {} {}x",
                                                 depth_source ? "depth" : "colour", src_format,
                                                 src_key.base_tiles, src_key.pitch,
                                                 src_key.samples));
        break;
      }
      // mcla_gpu_census_scale: a copy of an image of the screen that
      // lands away from where it was read. At a fractional scale its host
      // offset is rounded, so these are the copies a rounding can move.
      if (census_scale_ && (dx != 0 || dy != 0) && edram_->IsScreenImage(src_size)) {
        ++stats_.census_moved;
        const uint64_t id = uint64_t(key.base_page) << 24 ^ uint64_t(level) << 20 ^
                            uint64_t(uint16_t(dx)) << 4 ^ uint64_t(uint16_t(dy)) << 36 ^
                            uint64_t(src_key.base_tiles) << 48;
        if (census_moved_logged_.size() < 64 && census_moved_logged_.insert(id).second) {
          REXLOG_INFO("[gpu] census scale: resolve of {} (an image of the screen, declared {}x{}) "
                      "into {} level {} rect ({}, {})-({}, {}) moved by ({}, {}) from its source",
                      DescribeEdramKey(src_key), (src_size >> 18) + 1,
                      ((src_size >> 3) & 0x7FFFu) + 1, key.Describe(), level, tx0, ty0, tx1, ty1,
                      dx, dy);
        }
      }
      // The host samples to read, by the source target's own count (an image of the screen the
      // guest multisamples has the host's, which may be more or fewer than the guest's). With one
      // host sample every selection reads it, once. When the copy reads every guest sample and
      // the host has another count, it reads every host sample once, which weighs them equally
      // whatever their number (4x on 2 host samples: each stands for two guest samples). Otherwise,
      // for each guest sample, the host sample nearest to where it sits (the same one when the
      // host has the guest's count; a depth copy reads one).
      // CHECK: the pause menu's and the map's world view (a guest 4x source) on 1 and on 2 host
      // samples, at MSAA off, 2x, 4x and 8x with the D3D12 debug layer and Vulkan validation: the
      // plain 2D view of the one-sample depth and colour read by the non-multisampled pipelines
      // (copy, fused depth, encode), the scene colour and depth products of the three tile copies
      // equal to the multisampled ones (depth: one sample, colour: the mean of the host samples),
      // and the occlusion pass reading the same depth sample (Summary::host_sample).
      uint32_t host_samples[8] = {};
      uint32_t count = 0;
      const bool host_multisampled = src->host_samples > 1;
      if (!host_multisampled) {
        host_samples[count++] = 0;
      } else if (guest_count == samples && samples > 1 && src->host_samples != samples) {
        for (uint32_t s = 0; s < src->host_samples; ++s) host_samples[count++] = s;
      } else {
        for (uint32_t i = 0; i < guest_count; ++i) {
          host_samples[count++] = HostSampleOf(guest_samples[i], samples, src->host_samples);
        }
      }
      // EDRAM ownership: the copy reads every bit of the source's
      // words -- a depth source's stencil too, which the resolve memory keeps.
      // Unless all of it is the source's own and unmarked, the map sees it:
      // an inherited copy comes back by its number (reach).
      if (edram_->aliasing()) {
        const cpu_timing::Scope notes_timed(cpu_timing::Section::kResolveEdram);
        const plume::RenderRect read(tx0 - dx, ty0 - dy, tx1 - dx, ty1 - dy);
        EdramTargets::Accesses access;
        access.aspect[EdramTargets::kMain] = EdramTargets::Access::kRead;
        access.aspect[EdramTargets::kStencil] = EdramTargets::Access::kRead;
        if (!edram_->SettledClean(*src, read, access)) {
          if (++resolve_serial_ == 0) {
            resolve_serial_ = 1;
          }
          RecentResolve& recent = recent_[resolve_serial_ % kRecentResolves];
          recent.id = resolve_serial_;
          recent.key = key;
          recent.level = level;
          recent.x0 = tx0;
          recent.y0 = ty0;
          recent.x1 = tx1;
          recent.y1 = ty1;
          EdramEvent event;
          event.kind = EdramEvent::Kind::kResolve;
          event.dest_page = key.base_page;
          event.dest_format = key.format;
          event.dest_width = key.width;
          event.dest_height = key.height;
          event.resolve = resolve_serial_;
          edram_->Note(*src, read, access, event);
        }
      }
      uint32_t sample_slot = 0, stencil_slot = 0;
      if (!edram_->SampleSlots(*src, &sample_slot, &stencil_slot)) {
        Fail(Failure::kSourceView, std::format("tile {}", src_key.base_tiles));
        break;
      }
      std::string why;
      // The product at the source target's scale: the copy is
      // then 1:1 in host pixels.
      const Scale resolution_scale = src->scale;
      if (watch::Active() && watch::TouchesKey(key)) {
        watch::Log(std::format(
            "resolve into {} level {} rect ({}, {})-({}, {}) from {} {}@{} pitch {} {}x at {}x{}",
            key.Describe(), level, tx0, ty0, tx1, ty1, depth_source ? "depth" : "colour",
            src_format, src_key.base_tiles, src_key.pitch, src_key.samples, resolution_scale,
            (r.flags & kEventInsideEndTiling) ? ", inside EndTiling" : ""));
      }
      Product* p = Activate(key, host.format, resolution_scale, list, &why);
      if (!p) {
        Fail(Failure::kProduct, std::format("{}: {}", key.Describe(), why));
        break;
      }
      // A product of a side view is read at its own scale (Product::own_scale). Told again by each
      // resolve into it, which is one source's: a product that two identities write, at two scales,
      // would be made again at each of them (Activate), so a class has to take all of its sources.
      const bool sun_atlas = src->side_view == SideView::kShadow && depth_source && level == 0 &&
                             key.format == uint32_t(xe::TextureFormat::k_24_8) &&
                             key.width == 1280 && key.height == 1280;
      if (sun_atlas && !p->coverage[0].complete()) {
        cascade_schedule::atlas_ready_scale.store(0, std::memory_order_release);
      }
      p->sun_atlas |= sun_atlas;
      p->source_view = src->side_view;
      if (p->own_scale() && !p->own_scale_logged) {
        // What a side view's product costs (the sun shadows' atlas: 25 MiB at 2x, 56 MiB at 3x).
        p->own_scale_logged = true;
        REXLOG_DEBUG("[gpu] resolve: {} is a product of the {} side view: {}x{} host texels ({}x the "
                    "guest's), {} level{}, {:.1f} MiB, read at its own scale",
                    key.Describe(), side_views::Name(src->side_view), resolution_scale.Edge(key.width),
                    resolution_scale.Edge(key.height), resolution_scale, key.levels(),
                    key.levels() == 1 ? "" : "s", double(ProductBytes(*p)) / 1048576.0);
      }
      plume::RenderFramebuffer* framebuffer = LevelFramebuffer(*p, level);
      plume::RenderPipeline* pipeline = Pipeline(depth_source, host_multisampled, host.format);
      if (!framebuffer || !pipeline) {
        Fail(framebuffer ? Failure::kPipeline : Failure::kProduct, key.Describe());
        break;
      }
      // An encode still waiting to read this level's texels runs first, or is
      // replaced when this copy writes all of them again.
      resolve_memory_->BeforeResolve(list, key, level, tx0, ty0, tx1, ty1);
      if (ghost_sample) {
        REXLOG_INFO(
            "[gpu] ghost resolve frame {} stripe {}..{} dst {:08x} fmt {} source {} "
            "target {} texture {} height {} gen {} layout {} slots {}/{} product {} texture {} "
            "previous texture {} height {} gen {} changed {}",
            frame_, ty0, ty1, key.base_page << 12, key.format, DescribeEdramKey(src_key),
            static_cast<const void*>(src), static_cast<const void*>(src->texture.get()),
            src->height, src->generation, static_cast<uint32_t>(src->layout), sample_slot,
            stencil_slot, static_cast<const void*>(p), static_cast<const void*>(p->texture.get()),
            prior_texture, prior_height, prior_generation, src->generation != prior_generation);
      }
      Push push{};
      push.source = sample_slot;
      push.stencil = depth_source ? stencil_slot : sample_slot;
      // Source pixel = destination pixel + offset, from where each origin
      // lands on the host (-d * s at a whole scale).
      push.offset_x = int32_t(resolution_scale.Edge(uint32_t(tx0 - dx))) -
                      int32_t(resolution_scale.Edge(uint32_t(tx0)));
      push.offset_y = int32_t(resolution_scale.Edge(uint32_t(ty0 - dy))) -
                      int32_t(resolution_scale.Edge(uint32_t(ty0)));
      push.samples = count;
      for (uint32_t i = 0; i < count; ++i) {
        push.samples |= host_samples[i] << (8 + 3 * i);
      }
      // The half-pixel gap at a scale. With the D3D pixel centre
      // the viewport adds half a guest pixel, s/2 host pixels: a full-screen
      // quad leaves the first host columns and rows of a scaled target
      // uncovered (Scale::HalfPixelGap), holding whatever was there. As Xenia
      // (resolve_resolution_scale_fill_half_pixel_offset, PA_SU_VTX_CNTL at the
      // resolve), the copy reads them from the first column/row surely covered;
      // here by the target's origin, not the copy's: the surface is drawn whole
      // at once and a tile's rectangle starts inside covered pixels.
      push.fill = 0;
      if (resolution_scale.HalfPixelGap() != 0 && larecomp::settings::mcla_gpu_resolve_fill_half_pixel.Get() &&
          larecomp::settings::mcla_gpu_work_17oct.Get()) {
        bool present = false;
        xreg::PA_SU_VTX_CNTL vtx;
        vtx.value = pre.Register(guest::reg::kPaSuVtxCntl, &present);
        if (!present) {
          if (!fill_no_register_logged_) {
            fill_no_register_logged_ = true;
            REXLOG_ERROR("[gpu] resolve: PA_SU_VTX_CNTL is not in the event window; the half-pixel "
                         "gap of scaled targets is not filled");
          }
        } else if (vtx.pix_center == xe::PixelCenter::kD3DZero) {
          push.fill = resolution_scale.HalfPixelGap();
          ++stats_.half_pixel_filled;
        }
        if (!fill_first_logged_ && present) {
          fill_first_logged_ = true;
          REXLOG_INFO("[gpu] resolve: first copy of a {}x target: PA_SU_VTX_CNTL {:#010x} (pixel "
                      "centre {}), the first {} host columns and rows read from the next one",
                      resolution_scale, vtx.value,
                      vtx.pix_center == xe::PixelCenter::kD3DZero ? "D3D" : "OpenGL", push.fill);
        }
        const int32_t sx0 = tx0 - dx, sy0 = ty0 - dy;  // the copy's origin in the target
        // A tile of predicated tiling resolves its own band (from y 256 or 512)
        // of the surface drawn whole: covered pixels, no gap there. The tiles
        // are the device's (BeginTiling); the game also resolves them itself.
        bool tile_origin = (r.flags & kEventInsideEndTiling) != 0;
        const uint32_t tiles = std::min(pre.DeviceDword(guest::kDevTileCount), guest::kMaxTiles);
        for (uint32_t i = 0; i < tiles && !tile_origin; ++i) {
          const uint32_t at = guest::kDevTileRects + 16 * i;
          tile_origin = int32_t(pre.DeviceDword(at)) == sx0 &&
                        int32_t(pre.DeviceDword(at + 4)) == sy0;
        }
        if (push.fill && (sx0 > 0 || sy0 > 0) && !tile_origin) {
          const uint64_t id = uint64_t(src_key.base_tiles) | uint64_t(src_key.format) << 16 |
                              uint64_t(src_key.pitch) << 24 | uint64_t(src_key.samples) << 40 |
                              uint64_t(depth_source) << 48;
          if (fill_offset_logged_.size() < 16 && fill_offset_logged_.insert(id).second) {
            REXLOG_WARN("[gpu] resolve: a {}x copy of {} {}@{} pitch {} {}x starts at ({}, {}), "
                        "not at the target's origin: a half-pixel gap at its own origin is not "
                        "filled (logged once per source)",
                        resolution_scale, depth_source ? "depth" : "colour", src_format,
                        src_key.base_tiles, src_key.pitch, src_key.samples, sx0, sy0);
          }
        }
      }
      float scale = std::ldexp(1.0f, int32_t(int8_t(uint8_t((flags >> 26) << 2)) >> 2));
      if (!depth_source && (src_format == 4 || src_format == 5)) {
        scale *= 32.0f;  // k_16_16(_16_16): the host's SNORM +-1 is +-32 (Xenia: bias + 5)
      }
      push.scale = scale / float(count);
      push.mode = full_mode;
      // A depth copy at a fractional scale takes the fast paths (waiting for its product, or
      // stored by the pass) only if the pass wrote the pixels its encode reads, on both axes.
      // Otherwise the encode reads the EDRAM planes at once, as before.
      bool depth_fractional_ok = false;
      if (depth_source && !resolution_scale.whole()) {
        depth_fractional_ok = DepthSampleWritten(resolution_scale, tx0, tx1, -dx, push.fill) &&
                              DepthSampleWritten(resolution_scale, ty0, ty1, -dy, push.fill);
        stats_.depth_fractional_kept += !depth_fractional_ok;
      }
      // The same bytes into the resolve memory: colour from the product just written,
      // depth from the EDRAM target (with stencil). Built before the pass: a fused depth copy
      // is written by the pass itself.
      ResolveMemory::Copy memory_copy;
      memory_copy.key = &key;
      memory_copy.level = level;
      memory_copy.x0 = tx0;
      memory_copy.y0 = ty0;
      memory_copy.x1 = tx1;
      memory_copy.y1 = ty1;
      memory_copy.mode = full_mode;
      memory_copy.resolution_scale = resolution_scale;
      if (depth_source) {
        memory_copy.depth = true;
        memory_copy.msaa = host_multisampled;
        memory_copy.source_slot = sample_slot;
        memory_copy.stencil_slot = stencil_slot;
        memory_copy.offset_x = -dx;
        memory_copy.offset_y = -dy;
        memory_copy.samples = push.samples;
        memory_copy.fill = push.fill;
        // A depth resolve into k_8_8_8_8: its RGBA8 product holds the dword's bytes
        // exactly, so the encode can read the product and wait like a colour one
        // (resolve_memory_cs.hlsl). At a whole scale the product texel at a guest texel's
        // centre is the pixel its EDRAM sample was copied to; at a fractional one the encode
        // finds that pixel, if the pass wrote it (depth_fractional_ok).
        if (mode == kModeDepthRaw8888 && (resolution_scale.whole() || depth_fractional_ok)) {
          memory_copy.product_slot =
              p->views.Slot(*device_, *heap_, *p->texture, p->format, key.levels(),
                            format::kHostSwizzleRGBA, "resolve product view");
          memory_copy.from_product = memory_copy.product_slot != kInvalidBindlessSlot;
        }
      } else {
        memory_copy.product_slot =
            p->views.Slot(*device_, *heap_, *p->texture, p->format, key.levels(),
                          format::kHostSwizzleRGBA, "resolve product view");
      }
      const plume::RenderRect scissor =
          EdramTargets::ScaledRect(plume::RenderRect(tx0, ty0, tx1, ty1), resolution_scale);
      const uint64_t host_pixels =
          uint64_t(scissor.right - scissor.left) * uint64_t(scissor.bottom - scissor.top);
      plume::RenderBox copy_box;
      bool encoded = false;  // the resolve memory has had the copy (fused: the pass writes it)
      if (larecomp::settings::mcla_gpu_resolve_texture_copy.Get() &&
          src->texture && p->texture &&
          resolve_variants::CanCopyRgba8({depth_source, host_multisampled, p->format}, src->format,
                                        level, push.mode, push.scale, push.fill) &&
          resolve_variants::Rgba8CopyBox(scissor, push.offset_x, push.offset_y,
                                       resolution_scale.Edge(src->width),
                                       resolution_scale.Edge(src->height), copy_box)) {
        //
        //
        using Layout = plume::RenderTextureLayout;
        const plume::RenderTextureBarrier before[] = {
            {src->texture.get(), Layout::COPY_SOURCE}, {p->texture.get(), Layout::COPY_DEST}};
        const plume::RenderTextureBarrier after[] = {
            {src->texture.get(), Layout::SHADER_READ}, {p->texture.get(), Layout::SHADER_READ}};
        list->setFramebuffer(nullptr);
        if (pass_timing_ && pass_timing_->records_labels()) {
          pass_timing_->Mark(list, "resolve RGBA8 texture copy");
        }
        list->barriers(plume::RenderBarrierStage::COPY, before, 2);
        list->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(p->texture.get()),
                                plume::RenderTextureCopyLocation::Subresource(src->texture.get()),
                                uint32_t(scissor.left), uint32_t(scissor.top), 0, &copy_box);
        list->barriers(plume::RenderBarrierStage::GRAPHICS | plume::RenderBarrierStage::COMPUTE,
                       after, 2);
        src->layout = Layout::SHADER_READ;
        p->layout = Layout::SHADER_READ;
        edram_->NoteCopyBarriers();
        ++stats_.texture_copies;
        stats_.texture_copy_pixels += host_pixels;
      } else {
        // The EDRAM planes are read by the pass, and by the encode's dispatch if there is one.
        edram_->Transition(list, *src, plume::RenderTextureLayout::SHADER_READ);
        // A depth copy that keeps its stencil byte (not the raw k_8_8_8_8 one, which waits for
        // its product) at a whole scale, or at a fractional one whose pixels the pass wrote: this
        // pass also stores the resolve memory's dwords, from the invocation that loaded each guest
        // texel's sample, the very depth and stencil the encode would load (resolve_ps.hlsl
        // RESOLVE_FUSED). The encode does everything else now, before the pass: the waiting
        // encodes over its pages, the uploads, the barrier, the page bookkeeping. Other cases,
        // and a pipeline that could not be made: the dispatch after the pass, as before.
        plume::RenderPipeline* fused_pipeline = nullptr;
        if (memory_copy.depth && !memory_copy.from_product && resolution_scale.whole() &&
            resolution_scale.n >= Scale::kDenominator) {
          fused_pipeline = resolve_memory_->FusedPipeline(host_multisampled, host.format, false);
        } else if (memory_copy.depth && !memory_copy.from_product && depth_fractional_ok) {
          fused_pipeline = resolve_memory_->FusedPipeline(host_multisampled, host.format, true);
        }
        struct FusedPush {
          Push resolve;
          ResolveMemory::FusedWrite write;
        } fused_push{};
        static_assert(sizeof(FusedPush) == ResolveMemory::kFusedPushBytes);
        bool in_pass = false;
        if (fused_pipeline) {
          memory_copy.fuse = true;
          encoded = true;
          resolve_memory_->Encode(list, memory_copy, &fused_push.write);
          in_pass = fused_push.write.scale_n != 0;
        }
        TransitionProduct(list, *p, plume::RenderTextureLayout::COLOR_WRITE);
        if (pass_timing_ && pass_timing_->records_labels() && sun_atlas && cascade_schedule::TileBit(r.sun_cascade)) {
          pass_timing_->Mark(list, cascade_schedule::kResolveLabels[r.sun_cascade - 1]);
        } else if (pass_timing_ && pass_timing_->records_labels()) {
          const char* from = depth_source ? format::DepthTargetFormat(src_format).guest_name
                                          : format::ColorTargetFormat(src_format).guest_name;
          const char* to = format::TextureHost(key.format).guest_name;
          pass_timing_->Mark(list, std::format("resolve {} {}x -> {} {}x{}", from, samples, to,
                                               key.width, key.height));
        }
        list->setFramebuffer(framebuffer);
        const plume::RenderViewport viewport(0.0f, 0.0f, float(resolution_scale.Edge(level_width)),
                                             float(resolution_scale.Edge(level_height)));
        list->setViewports(&viewport, 1);
        list->setScissors(&scissor, 1);
        if (in_pass) {
          resolve_memory_->BindFused(list);
          list->setPipeline(fused_pipeline);
          fused_push.resolve = push;
          list->setGraphicsPushConstants(0, &fused_push, 0, sizeof(fused_push));
        } else {
          passes_->Bind(list);
          list->setPipeline(pipeline);
          list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
        }
        list->drawInstanced(3, 1, 0, 0);
        list->setFramebuffer(nullptr);
        TransitionProduct(list, *p, plume::RenderTextureLayout::SHADER_READ);
      }
      // Its reduced copies are made again when next read; the fetches memoized
      // with them bind again (the pages' generation).
      ++p->writes;
      p->depth_source = depth_source;
      if (!p->reduced.empty()) {
        BumpGenerations(*p);
      }
      // The cells this activation now holds (the rectangle is 8-aligned
      // except where it stops at the level's edge).
      cpu_timing::Scope cells_timed(cpu_timing::Section::kResolveCells);
      if (level < p->coverage.size()) {
        Product::Coverage& c = p->coverage[level];
        c.last_write_frame = frame_;
        const uint32_t cx0 = uint32_t(tx0) / 8, cy0 = uint32_t(ty0) / 8;
        const uint32_t cx1 = std::min((uint32_t(tx1) + 7) / 8, c.cells_x);
        const uint32_t cy1 = std::min((uint32_t(ty1) + 7) / 8, c.cells_y);
        for (uint32_t cy = cy0; cy < cy1 && cx0 < cx1 && !c.complete(); ++cy) {
          // Bits [begin, end) of the row, a word at a time.
          size_t bit = size_t(cy) * c.cells_x + cx0;
          const size_t end = size_t(cy) * c.cells_x + cx1;
          while (bit < end) {
            const uint32_t shift = uint32_t(bit & 63);
            const size_t take = std::min<size_t>(64 - shift, end - bit);
            const uint64_t mask = (take == 64 ? ~uint64_t(0) : ((uint64_t(1) << take) - 1)) << shift;
            uint64_t& word = c.bits[bit >> 6];
            c.covered += uint32_t(std::popcount(mask & ~word));
            word |= mask;
            bit += take;
          }
        }
      }
      // Reach: the copy rewrote these cells; an inherited copy marks them again
      // when the map hands its number back (DrainInherited).
      if (level < p->inherited.size()) {
        UpdateInheritedCells(p->inherited[level], level_width, level_height, tx0, ty0, tx1, ty1,
                             false);
      }
      if (sun_atlas && p->coverage[0].complete() &&
          cascade_schedule::atlas_ready_scale.load(std::memory_order_relaxed) != resolution_scale.n) {
        //
        //
        cascade_schedule::atlas_ready_scale.store(resolution_scale.n, std::memory_order_release);
      }
      cells_timed.Stop();
      if (!depth_source && memory_copy.product_slot == kInvalidBindlessSlot) {
        Fail(Failure::kProduct, std::format("{}: no view for the resolve memory", key.Describe()));
      } else if (!encoded) {
        if (depth_source && !memory_copy.from_product && pass_timing_ &&
            pass_timing_->records_labels()) {
          pass_timing_->Mark(list, "resolve memory encode (depth)");
        }
        resolve_memory_->Encode(list, memory_copy);
      }
      if (vinyl_dest) {
        uint32_t cov = 0, cells = 0;
        if (level < p->coverage.size()) {
          cov = p->coverage[level].covered;
          cells = p->coverage[level].cells_x * p->coverage[level].cells_y;
        }
        REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} resolve-done key={} level={} active={} writes={} cov={}/{} layout={} host_tex={} src={} src_wh={}x{} src_rect=({},{})-({},{}) dst_rect=({},{})-({},{}) flags={:#x} clear={:#x}",
                    frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                    larecomp::vinyl_trace::NowMs(), key.Describe(), level, p->active,
                    p->writes, cov, cells, uint32_t(p->layout),
                    static_cast<const void*>(p->texture.get()), DescribeEdramKey(src_key),
                    src->width, src->height, x0, y0, x1, y1, tx0, ty0, tx1, ty1, flags,
                    flags & 0x300u);
      }
      ++stats_.copies;
      ++stats_.modes[mode & 0xFF];
      stats_.pixels += uint64_t(tx1 - tx0) * uint64_t(ty1 - ty0);
      stats_.host_pixels += host_pixels;
      const bool pre_tone_scene = (capture_hdr || capture) && !depth_source &&
          level == 0 && tx0 == 0 && uint32_t(tx1) == level_width &&
          temporal::MainColorSamples(src_key) != 0 &&
          temporal::ViewOfSamples(src_key.samples) == temporal::View::kPlay &&
          (key.base_page == 0x07FE0 || key.base_page == 0x07C48) &&
          p->format == plume::RenderFormat::R16G16B16A16_FLOAT;
      if (capture) {
        *capture = {p, src_key, level, std::max(p->scale.Edge(key.width) >> level, 1u),
                    std::max(p->scale.Edge(key.height) >> level, 1u), tx0, ty0, tx1, ty1, pre_tone_scene,
                    std::ldexp(1.0f, int32_t(int8_t(uint8_t((flags >> 26) << 2)) >> 2)), (full_mode & kFlagSwapRedBlue) != 0, (full_mode & kFlagSourceCeiling7e3) != 0};
      }
      if (capture_hdr && pre_tone_scene) {
        summary.visual_scene = p;
        summary.visual_y0 = uint32_t(ty0);
        summary.visual_y1 = uint32_t(ty1);
        summary.visual_swap_rb = (full_mode & kFlagSwapRedBlue) != 0;
      }
      if (depth_source) {
        summary.depth_copy = true;
        summary.source = src;
        summary.source_key = src_key;
        summary.sample_slot = sample_slot;
        summary.stencil_slot = stencil_slot;
        summary.host_sample = host_samples[0];
        summary.dest_address = key.base_page << 12;
        summary.dest_format = key.format;
        summary.dest_width = key.width;
        summary.dest_height = key.height;
        summary.x0 = tx0 - dx;
        summary.y0 = ty0 - dy;
        summary.x1 = tx1 - dx;
        summary.y1 = ty1 - dy;
      }
    } while (false);
    if (edram_->aliasing()) {
      // Outside a tiled section the map answered at the Note (reach).
      DrainInherited();
    }
  } else {
    ++stats_.clear_only;
  }

  summary.clears_depth = (flags & 0x200) != 0;

  // The clears the call asked for, after the copy, on the aligned rectangle. Their own mark: the
  // GPU time of the clears is not billed to the copy's last label ("resolve memory encode (depth)").
  if ((flags & 0x300) != 0 && pass_timing_ && pass_timing_->records_labels()) {
    pass_timing_->Mark(list, "resolve clears (in the resolve call)");
  }
  if (flags & 0x100) {
    if (depth_source || source > 3) {
      Fail(Failure::kNoSource, std::format("colour clear of source {}", source));
    } else {
      EdramKey key;
      uint32_t format = 0;
      int32_t bias = 0;
      key_of(source, &key, &format, &bias);
      bool unset = false;
      const uint32_t size = declared_size(uint32_t(ax1), uint32_t(ay1));
      EdramTargets::Target* target =
          edram_->Get(key, uint32_t(ay1), edram_->ScaleOf(key, size), size, list, &unset);
      if (target) {
        float color[4] = {};
        if (r.flags & kEventHasColor) {
          for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t bits = LoadBe32(r.clear_color + 4 * i);
            std::memcpy(&color[i], &bits, 4);
          }
        }
        float value[4];
        EncodeColorClear(format, bias, color, value);
        if (edram_->ClearColor(list, *target, plume::RenderRect(ax0, ay0, ax1, ay1), value)) {
          ++stats_.color_clears;
          summary.clears_main_colour = temporal::MainColorSamples(key) != 0;
        }
        list->setFramebuffer(nullptr);
      } else {
        Fail(Failure::kSourceFormat, "colour clear target");
      }
    }
  }
  if (flags & 0x200) {
    {
      EdramKey key;
      uint32_t format = 0;
      int32_t bias = 0;
      key_of(4, &key, &format, &bias);
      bool unset = false;
      const uint32_t size = declared_size(uint32_t(ax1), uint32_t(ay1));
      EdramTargets::Target* target =
          edram_->Get(key, uint32_t(ay1), edram_->ScaleOf(key, size), size, list, &unset);
      if (target) {
        if (edram_->ClearDepthStencil(list, *target, plume::RenderRect(ax0, ay0, ax1, ay1), true,
                                      true, r.clear_z, r.clear_stencil)) {
          ++stats_.depth_clears;
        }
        list->setFramebuffer(nullptr);
      } else {
        Fail(Failure::kSourceFormat, "depth clear target");
      }
    }
  }
  return summary;
}

// ---------------------------------------------------------------------------
// housekeeping
// ---------------------------------------------------------------------------

uint64_t ResolveCache::ProductBytes(const Product& p) {
  uint64_t bytes = TextureBytes(p.scale.Edge(p.key.width), p.scale.Edge(p.key.height),
                                p.key.levels(), p.format);
  for (const auto& reduced : p.reduced) {
    bytes += TextureBytes(reduced->image.width, reduced->image.height, 1, reduced->image.format);
  }
  return bytes;
}

void ResolveCache::EvictSome() {
  for (auto it = products_.begin(); it != products_.end();) {
    Product& p = *it->second;
    if (!p.active && p.last_frame + kEvictFrames < frame_) {
      if (resolve_memory_->Waiting(p.key)) {
        // An encode still waiting reads it through its slot: it
        // lives until that encode is recorded.
        ++stats_.evictions_put_off;
        ++it;
        continue;
      }
      device_->NoteReleased(ProductBytes(p));
      if (TraceVinylKey(p.key)) {
        REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} product-evict key={} inactive_since={}",
                    frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                    larecomp::vinyl_trace::NowMs(), p.key.Describe(), p.last_frame);
      }
      RetireProduct(p);
      ++stats_.evicted;
      it = products_.erase(it);
    } else {
      ++it;
    }
  }
}

void ResolveCache::RetireProduct(Product& p) {
  ReleaseReduced(p);
  p.views.Release(*frames_, *heap_);
  for (auto& framebuffer : p.level_framebuffers) {
    frames_->Retire(std::move(framebuffer));
  }
  for (auto& view : p.level_views) {
    frames_->Retire(std::move(view));
  }
  frames_->Retire(std::move(p.texture));
}

TrimResult ResolveCache::Trim(uint64_t idle_frames, uint64_t bytes, uint32_t max_items) {
  TrimResult result;
  std::vector<Product*> idle;
  for (const auto& [key, product] : products_) {
    // An active product is what the guest last rendered into that memory, and
    // what its fetches read: it stays. The others wait in the reservoir for
    // their key to be resolved again, and are made empty then.
    if (!product->active && product->last_frame + idle_frames < frame_) {
      idle.push_back(product.get());
    }
  }
  std::sort(idle.begin(), idle.end(),
            [](const Product* a, const Product* b) { return a->last_frame < b->last_frame; });
  for (Product* p : idle) {
    if (result.bytes >= bytes || result.items >= max_items) {
      break;
    }
    if (resolve_memory_->Waiting(p->key)) {
      // An encode still waiting reads it through its slot: it lives until that
      // encode is recorded.
      ++stats_.evictions_put_off;
      continue;
    }
    result.bytes += ProductBytes(*p);
    ++result.items;
    const TextureKey key = p->key;
    if (TraceVinylKey(key)) {
      REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} product-trim key={} inactive_since={}",
                  frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                  larecomp::vinyl_trace::NowMs(), key.Describe(), p->last_frame);
    }
    RetireProduct(*p);
    ++stats_.evicted;
    products_.erase(key);
  }
  if (result.items) {
    device_->NoteReleased(result.bytes);
    textures_->BumpEpoch();  // no memoized binding may name a released slot
  }
  return result;
}

uint64_t ResolveCache::HeldBytes() const {
  uint64_t bytes = 0;
  for (const auto& [key, product] : products_) {
    bytes += ProductBytes(*product);
  }
  return bytes;
}

std::string ResolveCache::TakeSummary(uint64_t frames) {
  const double f = frames ? double(frames) : 1.0;
  size_t active = 0;
  for (const auto& [key, p] : products_) {
    active += p->active;
  }
  std::string modes;
  for (uint32_t m = 0; m < kModeCount; ++m) {
    if (stats_.modes[m]) {
      modes += std::format("{}{} {}", modes.empty() ? "" : ", ", ModeName(m), stats_.modes[m]);
    }
  }
  std::string failures;
  for (uint32_t i = 0; i < uint32_t(Failure::kCount); ++i) {
    if (stats_.failures[i]) {
      failures += std::format("{}{} {}", failures.empty() ? "" : ", ", FailureName(i),
                              stats_.failures[i]);
    }
  }
  std::string text = std::format(
      "resolves {:.1f}/frame: {} copied ({:.2f} Mpixel/frame), {} clear only, clears {} colour {} "
      "depth | conversions [{}] | failed [{}] | products {} ({} active), created {} ({} made "
      "again at another scale), activated "
      "{}, deactivated by overlap {} / CPU {}, evicted {} ({} put off) | partial {}, half-pixel "
      "filled {}, "
      "misaligned {}, source "
      "from registers {}, made at another pitch {} | fetch lookups {}, found {} ({} by image, {} "
      "by image base, {} of a level not wholly written) | "
      "locks {} ({} of an active product, {} written back: {} pages, {:.2f} ms total, {:.2f} ms "
      "max, {} failed) | reduced copies for smaller scales: {} made ({} new)",
      double(stats_.resolves) / f, stats_.copies, double(stats_.pixels) / f / 1e6,
      stats_.clear_only, stats_.color_clears, stats_.depth_clears,
      modes.empty() ? "none" : modes, failures.empty() ? "none" : failures, products_.size(),
      active, stats_.created, stats_.remade_for_scale, stats_.activated,
      stats_.deactivated_by_overlap,
      stats_.deactivated_by_cpu, stats_.evicted, stats_.evictions_put_off, stats_.partial,
      stats_.half_pixel_filled,
      stats_.misaligned,
      stats_.from_registers, stats_.other_pitch, stats_.finds, stats_.found,
      stats_.found_by_image, stats_.found_by_image_base, stats_.found_incomplete, stats_.locks,
      stats_.locks_on_products,
      stats_.locks_written_back,
      stats_.pages_written_back, double(stats_.write_back_ns) / 1e6,
      double(stats_.write_back_max_ns) / 1e6, stats_.write_back_failures, stats_.reduced_made,
      stats_.reduced_created);
  text += std::format(" | {:.2f} host Mpixel/frame", double(stats_.host_pixels) / f / 1e6);
  if (larecomp::settings::mcla_gpu_resolve_texture_copy.Get() || stats_.texture_copies != 0) {
    text += std::format(" | texture copies {:.1f}/frame ({:.2f} host Mpixel/frame)",
                        double(stats_.texture_copies) / f, double(stats_.texture_copy_pixels) / f / 1e6);
  }
  if (census_scale_) {
    text += std::format(" | census scale: {} copies of an image of the screen moved from their "
                        "source",
                        stats_.census_moved);
  }
  if (stats_.depth_fractional_kept) {
    text += std::format(" | depth copies at a fractional scale encoded at once, the pass did not "
                        "write the pixels they read: {:.1f}/frame",
                        double(stats_.depth_fractional_kept) / f);
  }
  if (stats_.hud_map_drawn || stats_.hud_map_held) {
    text += std::format(" | HUD radar: {} drawn, {} held, {} held-product reads",
                        stats_.hud_map_drawn, stats_.hud_map_held, stats_.hud_map_reads);
  }
  stats_ = Stats{};
  return text;
}

}  // namespace mcla::gpu
