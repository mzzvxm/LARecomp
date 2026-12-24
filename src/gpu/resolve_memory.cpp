// MCLA GPU renderer -- the resolve memory. See resolve_memory.h.
//
// Model followed: Xenia's shared memory (ReXGlue SDK src/graphics/
// shared_memory.cpp and the resolve and texture-load shaders it feeds;
// Copyright Ben Vanik and the Xenia authors, BSD-3-Clause): a resolve's bytes
// live in GPU memory, in the guest's layout, and a texture is loaded from
// there. Here it serves only what the resolve products cannot.
// The layout arithmetic is the SDK's texture_util on the CPU and its port in
// hlsl/resolve_memory.hlsli on the GPU.

#include "resolve_memory.h"

#include <algorithm>
#include <cstring>
#include <format>

#include "settings/larecomp_settings.h"
#include <rex/xenos/texture.h>
#include <rex/logging/log_category.h>

#include "cache_insert.h"
#include "cpu_timing.h"
#include "descriptors.h"
#include "device.h"
#include "edram.h"
#include "format.h"
#include "frame.h"
#include "host_passes.h"
#include "host_shaders.h"
#include "pass_timing.h"
#include "thread_load.h"
#include "upload.h"
#include "watch.h"
#include "../mc_engine/hooks/vinyl_trace.h"


namespace mcla::gpu {

namespace xe = rex::xenos;

namespace {

bool TraceVinylKey(const TextureKey& key) {
  return larecomp::vinyl_trace::Enabled() &&
         larecomp::vinyl_trace::Matches(key.base_page, key.mip_page, key.width, key.height,
                                        key.format, key.mip_max_level);
}

}  // namespace

namespace {

// hlsl/resolve_memory_cs.hlsl EncodePush, dword for dword.
struct EncodePush {
  uint32_t source;
  uint32_t stencil;
  int32_t offset_x;
  int32_t offset_y;
  uint32_t samples;
  float scale;
  uint32_t mode;
  uint32_t level;
  uint32_t address;
  uint32_t pitch;
  uint32_t layout;
  uint32_t tail;
  uint32_t rect0;
  uint32_t rect1;
  int32_t group_x0;
  uint32_t resolution_scale;  // Scale::n
  uint32_t fill;
};
static_assert(sizeof(EncodePush) == 68);

// hlsl/resolve_memory_ps.hlsl DecodePush.
struct DecodePush {
  uint32_t address;
  uint32_t pitch;
  uint32_t layout;
  uint32_t tail;
  uint32_t reserved[4];
};
static_assert(sizeof(DecodePush) == 32);

// hlsl/resolve_memory_ps.hlsl kDecode*.
enum DecodeKind : uint32_t {
  kDecodeR8 = 0,
  kDecodeB5G5R5A1 = 1,
  kDecodeR8G8B8A8 = 2,
  kDecodeR16G16B16A16F = 3,
  kDecodeR32F = 4,
  kDecodeDepthUnorm24 = 5,
  kDecodeDepthFloat20e4 = 6,
  kDecodeR32G32F = 7,
};

// hlsl/resolve_memory_vertex_cs.hlsl VertexPush, dword for dword.
struct VertexPush {
  uint32_t address;
  uint32_t stride;
  uint32_t first;
  uint32_t vertices;
  uint32_t sources;
  uint32_t flags;  // bit 0: fold
  uint32_t dst_offset;
  uint32_t reserved;
  uint32_t modes[4];
  uint32_t reserved2[4];
};
static_assert(sizeof(VertexPush) == 64);

uint32_t BlockLog2(uint32_t bytes_per_block) {
  switch (bytes_per_block) {
    case 1: return 0;
    case 2: return 1;
    case 4: return 2;
    case 8: return 3;
    default: return UINT32_MAX;
  }
}

// The decode of a texture format: its host format and the shader's kind, as
// format.h TextureHost loads it from guest memory.
bool DecodeOf(const TextureKey& key, uint32_t* kind, plume::RenderFormat* format,
              std::string* why) {
  const format::TextureHostFormat host = format::TextureHost(key.format);
  if (host.status != format::Status::kOk) {
    *why = std::format("format {} has no host format", uint32_t(key.format));
    return false;
  }
  if (host.decompress != format::TextureDecompress::kNone) {
    *why = std::format("{} is block-compressed, which the decode does not read",
                       host.guest_name);
    return false;
  }
  *format = host.format;
  switch (host.load) {
    case format::TextureLoad::kR5G5B5A1ToB5G5R5A1:
      *kind = kDecodeB5G5R5A1;
      return true;
    case format::TextureLoad::kDepthUnorm24:
      *kind = kDecodeDepthUnorm24;
      return true;
    case format::TextureLoad::kDepthFloat20e4:
      *kind = kDecodeDepthFloat20e4;
      return true;
    case format::TextureLoad::kCopy:
      switch (host.format) {
        case plume::RenderFormat::R8_UNORM: *kind = kDecodeR8; return true;
        case plume::RenderFormat::R8G8B8A8_UNORM: *kind = kDecodeR8G8B8A8; return true;
        case plume::RenderFormat::R16G16B16A16_FLOAT: *kind = kDecodeR16G16B16A16F; return true;
        case plume::RenderFormat::R32_FLOAT: *kind = kDecodeR32F; return true;
        case plume::RenderFormat::R32G32_FLOAT: *kind = kDecodeR32G32F; return true;
        default: break;
      }
      break;
  }
  *why = std::format("{} ({}) has no decode from the resolve memory", host.guest_name,
                     format::PlumeFormatName(host.format));
  return false;
}

// The destination formats DecodeOf can give, listed for the host builder
// (Initialize), likeliest first: the first two are the decodes the measured
// drives log (k_8_8_8_8; k_24_8 read as R32_FLOAT); the others are float16
// colour, the rain's particle state and k_8. B5G5R5A1
// (k_1_5_5_5) is the one the decode keeps for itself (host_precache.h): an
// optional render target format, and no log of the measured drives has a
// decode into it.
constexpr plume::RenderFormat kListedDecodes[] = {
    plume::RenderFormat::R8G8B8A8_UNORM, plume::RenderFormat::R32_FLOAT,
    plume::RenderFormat::R16G16B16A16_FLOAT, plume::RenderFormat::R32G32_FLOAT,
    plume::RenderFormat::R8_UNORM,
};

// The decode pipeline's name: the debug name, and the entry's in the host
// precache's log.
std::string DecodePipelineName(plume::RenderFormat format) {
  return std::format("resolve memory decode -> {}", format::PlumeFormatName(format));
}

// The fused depth resolve pipeline's key (ResolveMemory::fused_pipelines_, and the host
// precache's variant) and name; `fractional` is the variant for a fractional scale.
constexpr uint32_t FusedKeyOf(bool msaa, plume::RenderFormat format, bool fractional) {
  return (uint32_t(fractional) << 9) | (uint32_t(msaa) << 8) | uint32_t(format);
}
std::string FusedPipelineName(bool msaa, plume::RenderFormat format, bool fractional) {
  return std::format("resolve depth{} fused{} -> {}", msaa ? " msaa" : "",
                     fractional ? " fractional" : "", format::PlumeFormatName(format));
}

// The push layout word of a level: bits 0-1 bpb_log2, bit 2 tiled, bits 3-4 endian.
uint32_t LayoutBits(const texture_decode::Source& source, uint32_t bpb_log2) {
  return bpb_log2 | (source.tiled ? 4u : 0u) | ((source.endian & 3u) << 3);
}

uint32_t LevelPitch(const texture_decode::Source& source, uint32_t bpb_log2) {
  // Tiled: in blocks (texture_decode::BlockOffset); linear: in bytes.
  return source.tiled ? source.row_pitch_bytes >> bpb_log2 : source.row_pitch_bytes;
}

// By ResolveMemory::FlushReason: the pass-timing label of a batch (the
// end-of-frame one is Scene's) and the summary's name.
constexpr const char* kBatchLabels[] = {
    "resolve memory encode (batch)",
    "resolve memory encode (batch before depth)",
    "resolve memory encode (batch before a decode)",
    "resolve memory encode (batch before a vertex copy)",
    "resolve memory encode (batch before a resolve over it)",
    "resolve memory encode (batch before an upload under it)",
    "resolve memory encode (batch before a lock)",
    "resolve memory encode (batch before a product remake)",
};
constexpr const char* kReasonNames[] = {
    "end of frame", "depth", "decode",  "vertex copy", "resolve over one",
    "upload",       "lock",  "remake",
};
static_assert(std::size(kBatchLabels) == size_t(ResolveMemory::FlushReason::kCount));
static_assert(std::size(kReasonNames) == size_t(ResolveMemory::FlushReason::kCount));
// By the check's reader kind (mcla_gpu_resolve_memory_check).
constexpr const char* kCheckNames[] = {"decode", "vertex copy", "lock", "whole pool"};

}  // namespace

ResolveMemory::~ResolveMemory() {
  Shutdown();
}

bool ResolveMemory::Initialize(Device& device, FrameRing& frames, BindlessHeap& heap,
                               UploadRing& upload, GuestMemory& memory, HostPasses& passes,
                               TextureCache& textures, PassTiming& pass_timing) {
  device_ = &device;
  frames_ = &frames;
  heap_ = &heap;
  upload_ = &upload;
  memory_ = &memory;
  passes_ = &passes;
  textures_ = &textures;
  pass_timing_ = &pass_timing;
  subscriber_ = memory.Subscribe("resolve memory");
  if (subscriber_ == GuestMemory::kNoSubscriber) {
    // Without the watch a CPU write would never reach the pages: no silent
    // staleness, the renderer does not start.
    REXLOG_ERROR("[gpu] resolve memory: no write-watch queue; it cannot follow CPU writes");
    return false;
  }
  chunk_slot_.assign(kChunkCount, kNoChunk);
  page_flags_.assign(kPageCount, 0);
  page_sequence_.assign(kPageCount, 0);
  page_writer_.assign(kPageCount, 0xFF);
  page_writer_key_.assign(kPageCount, 0);
  page_writer_frame_.assign(kPageCount, 0);

  encode_set_builder_.begin();
  encode_pool_index_ = encode_set_builder_.addReadWriteByteAddressBuffer(0);  // u0
  encode_table_index_ = encode_set_builder_.addByteAddressBuffer(1);          // t1
  encode_set_builder_.end();
  decode_set_builder_.begin();
  decode_pool_index_ = decode_set_builder_.addByteAddressBuffer(0);   // t0
  decode_table_index_ = decode_set_builder_.addByteAddressBuffer(1);  // t1
  decode_set_builder_.end();
  vertex_set_builder_.begin();
  vertex_buffer_index_ = vertex_set_builder_.addReadWriteByteAddressBuffer(0);  // u0
  vertex_set_builder_.end();

  // The encode: the bindless texture set four times (spaces 0-3, the EDRAM's
  // and the products' views, as the host passes bind them), the memory
  // (space 4), the push range (b0, space 5).
  plume::RenderPipelineLayoutBuilder encode_builder;
  encode_builder.begin(/*isLocal=*/false, /*allowInputLayout=*/false);
  for (uint32_t set = 0; set < 4; ++set) {
    encode_builder.addDescriptorSet(heap.texture_set_builder());
  }
  encode_builder.addDescriptorSet(encode_set_builder_);
  encode_builder.addPushConstant(0, 5, sizeof(EncodePush), plume::RenderShaderStageFlag::COMPUTE);
  encode_builder.end();
  encode_layout_ = device.CreatePipelineLayout(encode_builder, "resolve memory encode layout");
  // The fused depth resolve (resolve_ps.hlsl RESOLVE_FUSED), a graphics pass over the
  // encode's resources: the same sets, the push range (b0, space 5) for the pixel shader.
  // Optional: without it every depth copy is encoded by the dispatch.
  plume::RenderPipelineLayoutBuilder fused_builder;
  fused_builder.begin(/*isLocal=*/false, /*allowInputLayout=*/false);
  for (uint32_t set = 0; set < 4; ++set) {
    fused_builder.addDescriptorSet(heap.texture_set_builder());
  }
  fused_builder.addDescriptorSet(encode_set_builder_);
  fused_builder.addPushConstant(0, 5, kFusedPushBytes, plume::RenderShaderStageFlag::PIXEL);
  fused_builder.end();
  fused_layout_ = device.CreatePipelineLayout(fused_builder, "resolve memory fused layout");
  // The decode: the memory (space 0), the push range (b0, space 1).
  plume::RenderPipelineLayoutBuilder decode_builder;
  decode_builder.begin(/*isLocal=*/false, /*allowInputLayout=*/false);
  decode_builder.addDescriptorSet(decode_set_builder_);
  decode_builder.addPushConstant(0, 1, sizeof(DecodePush), plume::RenderShaderStageFlag::PIXEL);
  decode_builder.end();
  decode_layout_ = device.CreatePipelineLayout(decode_builder, "resolve memory decode layout");
  // The vertex copy: the decode's set (pool and table, space 0),
  // the destination (space 1), the push range (b0, space 2).
  plume::RenderPipelineLayoutBuilder vertex_builder;
  vertex_builder.begin(/*isLocal=*/false, /*allowInputLayout=*/false);
  vertex_builder.addDescriptorSet(decode_set_builder_);
  vertex_builder.addDescriptorSet(vertex_set_builder_);
  vertex_builder.addPushConstant(0, 2, sizeof(VertexPush), plume::RenderShaderStageFlag::COMPUTE);
  vertex_builder.end();
  vertex_layout_ = device.CreatePipelineLayout(vertex_builder, "resolve memory vertex layout");
  if (!encode_layout_ || !decode_layout_ || !vertex_layout_) {
    return false;
  }
  for (uint32_t i = 0; i < 3; ++i) {
    const HostShaderBlob blob = ResolveMemoryEncodeShader(i > 0, i == 2);
    encode_shaders_[i] = device.CreateShader(blob.data, blob.size, "main", blob.name);
    if (!encode_shaders_[i]) {
      return false;
    }
    encode_pipelines_[i] = device.CreateComputePipeline(
        plume::RenderComputePipelineDesc(encode_layout_.get(), encode_shaders_[i].get(), 8, 8, 1),
        blob.name);
    if (!encode_pipelines_[i]) {
      return false;
    }
  }
  const HostShaderBlob decode = ResolveMemoryDecodeShader();
  decode_shader_ = passes.CreateShader(decode.data, decode.size, decode.name);
  if (!decode_shader_) {
    return false;
  }
  for (const plume::RenderFormat format : kListedDecodes) {
    passes.precache().Add(HostPrecache::Key(HostPrecache::kResolveDecode, uint32_t(format)),
                          DecodePipelineName(format),
                          [this, format] { return MakeDecodePipeline(format); });
  }
  // The fused depth resolve's pixel shaders and pipelines (into R32_FLOAT: k_24_8,
  // k_24_8_FLOAT and k_32_FLOAT, the depth copies that keep a stencil byte), listed for
  // the host builder, the multisampled source first.
  if (fused_layout_) {
    for (uint32_t msaa = 0; msaa < 2; ++msaa) {
      const HostShaderBlob blob = ResolveFusedPixelShader(msaa != 0, false);
      fused_shaders_[0][msaa] = passes.CreateShader(blob.data, blob.size, blob.name);
    }
    if (fused_shaders_[0][0] && fused_shaders_[0][1]) {
      for (const bool msaa : {true, false}) {
        passes.precache().Add(
            HostPrecache::Key(HostPrecache::kResolveFused,
                              FusedKeyOf(msaa, plume::RenderFormat::R32_FLOAT, false)),
            FusedPipelineName(msaa, plume::RenderFormat::R32_FLOAT, false), [this, msaa] {
              return MakeFusedPipeline(msaa, plume::RenderFormat::R32_FLOAT, false);
            });
      }
      // The variants for a fractional scale: the shaders are made here (cheap), their
      // pipelines listed only at such a scale (ListFractionalPrecache). Optional: without
      // them those copies are encoded by the dispatch.
      for (uint32_t msaa = 0; msaa < 2; ++msaa) {
        const HostShaderBlob blob = ResolveFusedPixelShader(msaa != 0, true);
        fused_shaders_[1][msaa] = passes.CreateShader(blob.data, blob.size, blob.name);
      }
    } else {
      fused_shaders_[0][0].reset();
      fused_shaders_[0][1].reset();
    }
  }
  const HostShaderBlob vertex = ResolveMemoryVertexShader();
  vertex_shader_ = device.CreateShader(vertex.data, vertex.size, "main", vertex.name);
  if (!vertex_shader_) {
    return false;
  }
  vertex_pipeline_ = device.CreateComputePipeline(
      plume::RenderComputePipelineDesc(vertex_layout_.get(), vertex_shader_.get(), 64, 1, 1),
      vertex.name);
  if (!vertex_pipeline_) {
    return false;
  }
  vertex_chunks_.clear();
  vertex_chunks_.resize(kFramesInFlight);

  pool_ = device.CreateBuffer(
      plume::RenderBufferDesc::DefaultBuffer(
          uint64_t(kInitialPoolChunks) * kChunkBytes,
          plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS),
      "resolve memory pool");
  table_ = device.CreateBuffer(plume::RenderBufferDesc::DefaultBuffer(
                                   uint64_t(kChunkCount) * 4, plume::RenderBufferFlag::STORAGE),
                               "resolve memory table");
  if (!pool_ || !table_) {
    return false;
  }
  pool_chunks_ = kInitialPoolChunks;
  check_ = larecomp::settings::mcla_gpu_resolve_memory_check.Get();
  if (check_) {
    ref_pool_ = device.CreateBuffer(
        plume::RenderBufferDesc::DefaultBuffer(
            uint64_t(kInitialPoolChunks) * kChunkBytes,
            plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS),
        "resolve memory pool (check reference)");
    if (!ref_pool_) {
      REXLOG_ERROR("[gpu] resolve memory check: the reference pool could not be made");
      return false;
    }
    check_jobs_.clear();
    check_jobs_.resize(kFramesInFlight);
    REXLOG_INFO("[gpu] resolve memory check: on (mcla_gpu_resolve_memory_check): a reference pool, "
                "every encode also runs at once into it; compared at each decode, vertex copy and "
                "lock write-back and for the whole pool every {} frames. Slow by design.",
                kCheckSweepFrames);
  }
  return MakeSets();
}

void ResolveMemory::Shutdown() {
  // The host builder's functions name this decode's shader and layout: stop it
  // first (the resolve cache has, when it ran).
  if (passes_) {
    passes_->precache().Stop();
  }
  // The GPU is idle and the heap goes next: nothing is handed back to it.
  CheckFinish();
  check_jobs_.clear();
  check_writes_.clear();
  check_events_.clear();
  batch_done_.reset();
  readback_wait_ = nullptr;
  readback_ref_buffer_.reset();
  ref_encode_set_.reset();
  ref_pool_.reset();
  for (auto& [key, d] : decoded_) {
    d->views.Drop();
  }
  pending_.clear();
  chosen_.clear();
  choose_spans_.clear();
  last_batch_.clear();
  ahead_.clear();
  ahead_spans_.clear();
  lock_spans_.clear();
  ahead_pages_.clear();
  readback_buffer_.reset();
  readback_bytes_ = 0;
  readback_fence_.reset();
  readback_list_.reset();
  decoded_.clear();
  decoded_regions_.Clear();
  decoded_owners_.clear();
  decode_pipelines_.clear();
  decode_shader_.reset();
  fused_pipelines_.clear();
  for (auto& row : fused_shaders_) {
    for (auto& shader : row) {
      shader.reset();
    }
  }
  vertex_chunks_.clear();
  vertex_pipeline_.reset();
  vertex_shader_.reset();
  vertex_layout_.reset();
  for (auto& pipeline : encode_pipelines_) {
    pipeline.reset();
  }
  for (auto& shader : encode_shaders_) {
    shader.reset();
  }
  encode_set_.reset();
  decode_set_.reset();
  encode_layout_.reset();
  decode_layout_.reset();
  fused_layout_.reset();
  pool_.reset();
  table_.reset();
  chunk_slot_.clear();
  page_flags_.clear();
  page_sequence_.clear();
  page_writer_.clear();
  page_writer_key_.clear();
  page_writer_frame_.clear();
  writer_keys_.clear();
  writer_key_index_.clear();
  edram_ = nullptr;
  reach_ = false;
  decode_logged_.clear();
  late_logged_.clear();
  device_ = nullptr;
  frames_ = nullptr;
  heap_ = nullptr;
  upload_ = nullptr;
  memory_ = nullptr;
  passes_ = nullptr;
  textures_ = nullptr;
  pass_timing_ = nullptr;
}

bool ResolveMemory::MakeSets() {
  std::unique_ptr<plume::RenderDescriptorSet> encode =
      device_->CreateDescriptorSet(encode_set_builder_, 2, 0, "resolve memory encode set");
  std::unique_ptr<plume::RenderDescriptorSet> decode =
      device_->CreateDescriptorSet(decode_set_builder_, 2, 0, "resolve memory decode set");
  if (!encode || !decode) {
    return false;
  }
  const uint64_t pool_bytes = uint64_t(pool_chunks_) * kChunkBytes;
  encode->setBuffer(encode_pool_index_, pool_.get(), pool_bytes);
  encode->setBuffer(encode_table_index_, table_.get(), uint64_t(kChunkCount) * 4);
  decode->setBuffer(decode_pool_index_, pool_.get(), pool_bytes);
  decode->setBuffer(decode_table_index_, table_.get(), uint64_t(kChunkCount) * 4);
  // mcla_gpu_resolve_memory_check: the encode's set over the reference pool.
  std::unique_ptr<plume::RenderDescriptorSet> reference;
  if (check_ && ref_pool_) {
    reference = device_->CreateDescriptorSet(encode_set_builder_, 2, 0,
                                             "resolve memory check encode set");
    if (!reference) {
      return false;
    }
    reference->setBuffer(encode_pool_index_, ref_pool_.get(), pool_bytes);
    reference->setBuffer(encode_table_index_, table_.get(), uint64_t(kChunkCount) * 4);
  }
  if (encode_set_) {
    // Lists in flight may still name the old sets.
    frames_->Retire(std::move(encode_set_));
    frames_->Retire(std::move(decode_set_));
  }
  if (ref_encode_set_) {
    frames_->Retire(std::move(ref_encode_set_));
  }
  encode_set_ = std::move(encode);
  decode_set_ = std::move(decode);
  ref_encode_set_ = std::move(reference);
  return true;
}

void ResolveMemory::BeginFrame(uint32_t slot) {
  level_memo_enabled_ = larecomp::settings::mcla_gpu_resolve_layout_memo.Get();
  slot_ = slot;
  ++frame_;
  // mcla_gpu_work_17oct off: as before 17/10 -- every encode at the end of its frame,
  // no batch counters.
  counters_ = larecomp::settings::mcla_gpu_work_17oct.Get();
  delay_ = counters_ ? std::min<uint32_t>(larecomp::settings::mcla_gpu_resolve_memory_encode_delay.Get(),
                                          kMaxEncodeDelay)
                     : 0;
  // The slot's last frame has completed (FrameRing::Advance waited for it):
  // its vertex copies are free again.
  if (slot < vertex_chunks_.size()) {
    for (VertexChunk& c : vertex_chunks_[slot]) {
      c.used = 0;
    }
  }
  if (check_ && slot < check_jobs_.size()) {
    // Same rule: the slot's last frame has completed, its copies out of the pools can be read.
    CheckVerify(check_jobs_[slot]);
    if (frame_ % kCheckSweepFrames == 2) {
      CheckLog("running");
    }
  }
  if (frame_ % 60 == 0) {
    EvictSome();
    ForgetAhead();
  }
}

void ResolveMemory::Fail(const char* what, const std::string& detail) {
  uint32_t& logged = failures_logged_[what];
  if (logged < 4) {
    ++logged;
    REXLOG_ERROR("[gpu] resolve memory: {}{}{}{}", what, detail.empty() ? "" : ": ", detail,
                 logged == 4 ? " (further ones counted, not logged)" : "");
  }
}

// ---------------------------------------------------------------------------
// pages and chunks
// ---------------------------------------------------------------------------

void ResolveMemory::Sync() {
  if (!memory_->HasInvalidations(subscriber_)) {
    return;
  }
  drained_.clear();
  memory_->Drain(subscriber_, drained_);
  for (const GuestMemory::Range& range : drained_) {
    if (range.length == 0) {
      continue;
    }
    const uint32_t first = range.start >> kPageShift;
    const uint32_t last =
        std::min((uint64_t(range.start) + range.length - 1) >> kPageShift, uint64_t(kPageCount - 1));
    bool any = false;
    for (uint32_t page = first; page <= last; ++page) {
      uint8_t& flags = page_flags_[page];
      if (!flags) {
        continue;
      }
      // The CPU's bytes win: the page goes back to guest memory, and is
      // uploaded again before the next pass that needs it.
      ++stats_.cpu_writes;
      if (flags & kNewer) {
        ++stats_.cpu_writes_newer;
      }
      flags = 0;
      page_sequence_[page] = ++sequence_;
      any = true;
    }
    if (any) {
      TouchDecoded(range.start, range.length, true);
    }
  }
}

bool ResolveMemory::EnsureChunk(plume::RenderCommandList* list, uint32_t chunk) {
  if (chunk >= kChunkCount) {
    Fail("an address beyond the physical memory", std::format("chunk {}", chunk));
    return false;
  }
  if (chunk_slot_[chunk] != kNoChunk) {
    return true;
  }
  if (used_chunks_ == pool_chunks_ && !GrowPool(list)) {
    return false;
  }
  chunk_slot_[chunk] = used_chunks_++;
  table_dirty_ = true;
  ++stats_.chunks_placed;
  return true;
}

bool ResolveMemory::GrowPool(plume::RenderCommandList* list) {
  // A quarter more (not double): the pool is video memory, and the first
  // doubling of a 512-chunk pool left 26 MiB of 64 unused in every logged run.
  const uint32_t step = std::max(kMinPoolGrowthChunks, pool_chunks_ / 4);
  const uint32_t chunks = std::min(pool_chunks_ + step, kChunkCount);
  if (chunks == pool_chunks_) {
    Fail("the pool holds every chunk already", "");
    return false;
  }
  std::unique_ptr<plume::RenderBuffer> bigger = device_->CreateBuffer(
      plume::RenderBufferDesc::DefaultBuffer(
          uint64_t(chunks) * kChunkBytes,
          plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS),
      "resolve memory pool");
  if (!bigger) {
    Fail("the pool could not grow", std::format("{} MiB", uint64_t(chunks) * kChunkBytes >> 20));
    return false;
  }
  // The old pool's bytes into the new one, after everything recorded so far.
  list->barriers(plume::RenderBarrierStage::COPY,
                 plume::RenderBufferBarrier(pool_.get(), plume::RenderBufferAccess::READ));
  list->barriers(plume::RenderBarrierStage::COPY,
                 plume::RenderBufferBarrier(bigger.get(), plume::RenderBufferAccess::WRITE));
  list->copyBufferRegion(plume::RenderBufferReference(bigger.get(), 0),
                         plume::RenderBufferReference(pool_.get(), 0),
                         uint64_t(used_chunks_) * kChunkBytes);
  frames_->Retire(std::move(pool_));
  pool_ = std::move(bigger);
  pool_chunks_ = chunks;
  pool_access_ = PoolAccess::kCopyWrite;
  ++stats_.pool_growths;
  if (check_ && !CheckGrowReference(list, chunks)) {
    // From here on nothing is compared.
    CheckLog("stopped: the reference pool could not grow");
    check_ = false;
  }
  REXLOG_INFO("[gpu] resolve memory: pool grown to {} MiB ({} chunks placed)",
              uint64_t(chunks) * kChunkBytes >> 20, used_chunks_);
  return MakeSets();
}

void ResolveMemory::UploadTable(plume::RenderCommandList* list) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kUploadPages);
  const uint64_t bytes = uint64_t(kChunkCount) * 4;
  const UploadSpan span = upload_->Allocate(slot_, bytes, 256);
  if (!span) {
    Fail("no upload memory for the chunk table", "");
    return;
  }
  std::memcpy(span.cpu, chunk_slot_.data(), size_t(bytes));
  list->barriers(plume::RenderBarrierStage::COPY,
                 plume::RenderBufferBarrier(table_.get(), plume::RenderBufferAccess::WRITE));
  list->copyBufferRegion(plume::RenderBufferReference(table_.get(), 0), span.reference(), bytes);
  table_dirty_ = false;
  table_read_barrier_ = true;
}

void ResolveMemory::PoolBarrier(plume::RenderCommandList* list, PoolAccess access) {
  switch (access) {
    case PoolAccess::kCopyWrite:
      // Uploads write disjoint pages: one barrier ahead of a run of them.
      if (pool_access_ != PoolAccess::kCopyWrite) {
        list->barriers(plume::RenderBarrierStage::COPY,
                       plume::RenderBufferBarrier(pool_.get(), plume::RenderBufferAccess::WRITE));
      }
      break;
    case PoolAccess::kComputeWrite:
      // Every time: two copies into the same pages keep their order (on D3D12
      // a UAV barrier once the pool is in the UAV state).
      list->barriers(plume::RenderBarrierStage::COMPUTE,
                     plume::RenderBufferBarrier(pool_.get(), plume::RenderBufferAccess::READ |
                                                                 plume::RenderBufferAccess::WRITE));
      break;
    case PoolAccess::kComputeRead:
      if (pool_access_ != PoolAccess::kComputeRead) {
        list->barriers(plume::RenderBarrierStage::COMPUTE,
                       plume::RenderBufferBarrier(pool_.get(), plume::RenderBufferAccess::READ));
      }
      break;
    case PoolAccess::kGraphicsRead:
      if (pool_access_ != PoolAccess::kGraphicsRead) {
        list->barriers(plume::RenderBarrierStage::GRAPHICS,
                       plume::RenderBufferBarrier(pool_.get(), plume::RenderBufferAccess::READ));
      }
      break;
    case PoolAccess::kGraphicsWrite:
      // Before the pass whose pixel shader stores (a fused depth resolve), every time as for
      // the compute write: it follows every earlier write to the same pages (a UAV barrier
      // once the pool is in the UAV state on D3D12), and the next reader's barrier waits for
      // it. Outside a render pass: the pass has not begun.
      list->barriers(plume::RenderBarrierStage::GRAPHICS,
                     plume::RenderBufferBarrier(pool_.get(), plume::RenderBufferAccess::READ |
                                                                 plume::RenderBufferAccess::WRITE));
      break;
    case PoolAccess::kCopyRead:
      if (pool_access_ != PoolAccess::kCopyRead) {
        list->barriers(plume::RenderBarrierStage::COPY,
                       plume::RenderBufferBarrier(pool_.get(), plume::RenderBufferAccess::READ));
      }
      break;
    case PoolAccess::kNone:
      break;
  }
  pool_access_ = access;
  if (table_read_barrier_) {
    list->barriers(plume::RenderBarrierStage::GRAPHICS | plume::RenderBarrierStage::COMPUTE,
                   plume::RenderBufferBarrier(table_.get(), plume::RenderBufferAccess::READ));
    table_read_barrier_ = false;
  }
}

void ResolveMemory::UploadPages(plume::RenderCommandList* list,
                                const std::vector<uint32_t>& pages) {
  if (pages.empty()) {
    return;
  }
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kUploadPages);
  const UploadSpan span = upload_->Allocate(slot_, uint64_t(pages.size()) * kPageBytes, 256);
  if (!span) {
    Fail("no upload memory for guest pages", std::format("{} pages", pages.size()));
    return;
  }
  PoolBarrier(list, PoolAccess::kCopyWrite);
  if (check_) {
    // The reference pool gets the same bytes in the same place (check mode).
    list->barriers(plume::RenderBarrierStage::COPY,
                   plume::RenderBufferBarrier(ref_pool_.get(), plume::RenderBufferAccess::WRITE));
  }
  // Runs of pages that sit next to each other in the pool go in one copy.
  size_t run_begin = 0;
  uint64_t run_pool = 0;
  uint32_t run_pages = 0;
  const auto flush = [&]() {
    if (run_pages) {
      list->copyBufferRegion(plume::RenderBufferReference(pool_.get(), run_pool),
                             plume::RenderBufferReference(span.buffer,
                                                          span.offset + run_begin * kPageBytes),
                             uint64_t(run_pages) * kPageBytes);
      if (check_) {
        list->copyBufferRegion(plume::RenderBufferReference(ref_pool_.get(), run_pool),
                               plume::RenderBufferReference(span.buffer,
                                                            span.offset + run_begin * kPageBytes),
                               uint64_t(run_pages) * kPageBytes);
      }
    }
  };
  for (size_t i = 0; i < pages.size(); ++i) {
    const uint32_t page = pages[i];
    const uint8_t* src = memory_->Read(page << kPageShift, kPageBytes);
    uint8_t* dst = span.cpu + i * kPageBytes;
    if (src) {
      std::memcpy(dst, src, kPageBytes);
      page_flags_[page] = uint8_t((page_flags_[page] | kValid) & ~kInherited);
      ++stats_.pages_uploaded;
    } else {
      // Not committed for the guest either; what the GPU writes there stays
      // the only content (logged: nothing should read such a page).
      std::memset(dst, 0, kPageBytes);
      Fail("a guest page that cannot be read", std::format("{:#010x}", page << kPageShift));
    }
    page_sequence_[page] = ++sequence_;
    const uint64_t pool = (uint64_t(chunk_slot_[page >> (kChunkShift - kPageShift)])
                           << kChunkShift) |
                          (uint64_t(page & (kPagesPerChunk - 1)) << kPageShift);
    if (run_pages && pool == run_pool + uint64_t(run_pages) * kPageBytes) {
      ++run_pages;
    } else {
      flush();
      run_begin = i;
      run_pool = pool;
      run_pages = 1;
    }
  }
  flush();
}

void ResolveMemory::ArmPages(const std::vector<uint32_t>& pages) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kArmPages);
  // Runs of consecutive pages, one Arm each.
  uint32_t run_start = 0, run_count = 0;
  const auto flush = [&]() {
    if (run_count) {
      memory_->Arm(run_start << kPageShift, run_count << kPageShift);
    }
  };
  for (uint32_t page : pages) {
    uint8_t& flags = page_flags_[page];
    if ((flags & kArmed) || !(flags & kValid)) {
      continue;
    }
    flags |= kArmed;
    if (run_count && page == run_start + run_count) {
      ++run_count;
    } else {
      flush();
      run_start = page;
      run_count = 1;
    }
  }
  flush();
}

void ResolveMemory::TouchDecoded(uint32_t start, uint32_t length, bool cpu) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kTouchDecoded);
  decoded_regions_.ForEachOverlap(start, length, [&](RegionIndex::Id id) {
    if (id >= decoded_owners_.size()) {
      return;
    }
    for (Decoded* d : decoded_owners_[id]) {
      if (cpu && d->decoded_sequence != 0 && frame_ - d->decoded_frame <= 2 &&
          late_logged_.size() < 16 &&
          std::find(late_logged_.begin(), late_logged_.end(), d->key) == late_logged_.end()) {
        // What was drawn with it until now came from the resolve's bytes.
        late_logged_.push_back(d->key);
        REXLOG_WARN("[gpu] resolve memory: the CPU wrote into {} {} frame(s) after it was "
                    "decoded from the resolve memory, at {:#010x} +{} (reported once "
                    "per key)",
                    d->key.Describe(), frame_ - d->decoded_frame, start, length);
      }
      if (d->key.base_page) {
        textures_->BumpProductGeneration(d->key.base_page);
      }
      if (d->key.mip_page) {
        textures_->BumpProductGeneration(d->key.mip_page);
      }
    }
  });
}

// ---------------------------------------------------------------------------
// encode
// ---------------------------------------------------------------------------

bool ResolveMemory::TouchPages(const TextureLevelStorage& storage, uint32_t bpb_log2,
                               uint32_t pitch, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                               uint32_t* first_page_out, uint32_t* page_span_out) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kTouchPages);
  const texture_decode::Source& source = storage.request.source;
  // Storage coordinates (blocks, with the packed tail's offset).
  const int32_t sx0 = x0 + int32_t(source.offset_x);
  const int32_t sx1 = x1 + int32_t(source.offset_x);
  const int32_t sy0 = y0 + int32_t(source.offset_y);
  const int32_t sy1 = y1 + int32_t(source.offset_y);
  const uint32_t first_page = storage.address >> kPageShift;
  const uint32_t page_span =
      uint32_t(((uint64_t(storage.address) + storage.extent + kPageBytes - 1) >> kPageShift) -
               first_page);
  *first_page_out = first_page;
  *page_span_out = page_span;
  touched_.assign(page_span, {0u, 0u});  // (touched, bytes covered)
  const auto touch = [&](uint64_t address, uint32_t covered) {
    const uint64_t page = address >> kPageShift;
    if (page < first_page || page >= uint64_t(first_page) + page_span) {
      return false;
    }
    auto& t = touched_[size_t(page - first_page)];
    t.first = 1;
    t.second += covered;
    return true;
  };
  bool inside = true;
  if (source.tiled) {
    // A 32x32 tile sits in one page (8 and 16 bpp share a page with 3 and 1
    // other tiles), or in two whole pages at 64 bpp.
    const uint32_t tile_bytes = 1024u << bpb_log2;
    for (int32_t ty = sy0 >> 5; ty <= (sy1 - 1) >> 5; ++ty) {
      for (int32_t tx = sx0 >> 5; tx <= (sx1 - 1) >> 5; ++tx) {
        const bool whole = tx * 32 >= sx0 && tx * 32 + 32 <= sx1 && ty * 32 >= sy0 &&
                           ty * 32 + 32 <= sy1;
        const uint64_t origin =
            uint64_t(storage.address) +
            uint32_t(xe::GetTiledOffset2D(tx * 32, ty * 32, pitch, bpb_log2));
        if (tile_bytes > kPageBytes) {
          inside &= touch(origin, whole ? kPageBytes : 0u);
          inside &= touch(origin + kPageBytes, whole ? kPageBytes : 0u);
        } else {
          inside &= touch(origin, whole ? tile_bytes : 0u);
        }
      }
    }
  } else {
    for (int32_t y = sy0; y < sy1; ++y) {
      const uint64_t row = uint64_t(storage.address) + uint64_t(y) * pitch;
      const uint64_t begin = row + (uint64_t(sx0) << bpb_log2);
      const uint64_t end = row + (uint64_t(sx1) << bpb_log2);
      for (uint64_t page = begin >> kPageShift; page <= (end - 1) >> kPageShift; ++page) {
        const uint64_t lo = std::max(begin, page << kPageShift);
        const uint64_t hi = std::min(end, (page + 1) << kPageShift);
        inside &= touch(page << kPageShift, uint32_t(hi - lo));
      }
    }
  }
  return inside;
}

bool ResolveMemory::LevelStorage(const TextureKey& key, uint32_t level, TextureLevelStorage& out) {
  if (!level_memo_enabled_) {
    return GetTextureLevelStorage(key, level, &out);
  }
  const LevelKey lookup{key, level};
  const size_t hash = TextureKeyHash{}(key) ^ (size_t(level) * 0x9E3779B9u);
  auto& memo = level_memo_[hash & (kLevelMemoEntries - 1)];
  const LevelResult& result = memo.GetOrCompute(lookup, [&] {
    LevelResult stored;
    stored.present = GetTextureLevelStorage(key, level, &stored.storage);
    return stored;
  });
  // Only address and layout are cached. They depend on the full key and level.
  //
  if (result.present) {
    out = result.storage;
  }
  return result.present;
}

bool ResolveMemory::Encode(plume::RenderCommandList* list, const Copy& copy, FusedWrite* fused) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kEncode);
  if (!copy.key) {
    ++stats_.encode_failures;
    Fail("missing resolve destination", "");
    return false;
  }
  const TextureKey& key = *copy.key;
  const auto fail = [&](const char* what) {
    ++stats_.encode_failures;
    Fail(what, std::format("{} level {}", key.Describe(), copy.level));
    return false;
  };
  if (fused) {
    *fused = FusedWrite{};
  }
  if (!list) {
    return fail("no command list");
  }
  if (copy.x1 <= copy.x0 || copy.y1 <= copy.y0) {
    return true;
  }
  TextureLevelStorage storage;
  cpu_timing::Scope layout_timed(cpu_timing::Section::kEncodeLayout);
  const bool have_storage = LevelStorage(key, copy.level, storage);
  layout_timed.Stop();
  if (!have_storage) {
    return fail("the destination level has no storage");
  }
  const texture_decode::Source& source = storage.request.source;
  const uint32_t bpb_log2 = BlockLog2(source.bytes_per_block);
  if (bpb_log2 == UINT32_MAX) {
    return fail("a destination block size the encode does not write");
  }
  if (copy.depth && bpb_log2 != 2) {
    return fail("a depth copy into a destination that is not 32 bpp");
  }
  const uint32_t pitch = LevelPitch(source, bpb_log2);

  // The pages the rectangle writes, and how many of their bytes: a page every
  // byte of which is written needs no upload.
  uint32_t first_page = 0, page_span = 0;
  if (!TouchPages(storage, bpb_log2, pitch, copy.x0, copy.y0, copy.x1, copy.y1, &first_page,
                  &page_span)) {
    return fail("a rectangle beyond the destination level's storage");
  }
  pages_.clear();
  uint32_t low_page = UINT32_MAX, high_page = 0;
  cpu_timing::Scope scan_timed(cpu_timing::Section::kEncodePages);
  for (uint32_t i = 0; i < page_span; ++i) {
    if (!touched_[i].first) {
      continue;
    }
    const uint32_t page = first_page + i;
    low_page = std::min(low_page, page);
    high_page = std::max(high_page, page);
    if (!EnsureChunk(list, page >> (kChunkShift - kPageShift))) {
      return fail("no pool chunk for the destination");
    }
    if (touched_[i].second < kPageBytes && !(page_flags_[page] & kValid)) {
      pages_.push_back(page);
    }
  }
  scan_timed.Stop();
  // A depth copy reads the EDRAM planes now, unless its product holds the same
  // bytes (from_product): then it joins the batch like a colour copy.
  const bool from_edram = copy.depth && !copy.from_product;
  // A fused copy (copy.fuse) is written by the resolve's pixel shader, in the pass that
  // follows this call; everything else is as for any copy that reads the EDRAM planes now.
  const bool in_pass = from_edram && copy.fuse && fused != nullptr;
  cpu_timing::Scope order_timed(cpu_timing::Section::kEncodeOrder);
  if (from_edram) {
    // Recorded now, after every colour encode waiting: their pages may overlap.
    const PageSpan span{low_page, high_page};
    FlushFor(list, FlushReason::kDepthEncode, &span, 1);
  } else if (counters_ && !pending_.empty() && !pages_.empty()) {
    // A page uploaded now under a waiting encode's: recorded
    // later, that encode lays its bytes over these. Counted; with a delay the
    // encodes over them are recorded first (with 0, as before).
    upload_spans_.clear();
    for (const uint32_t page : pages_) {
      bool under = false;
      for (const Pending& p : pending_) {
        if (page >= p.first_page && page <= p.last_page) {
          under = true;
          break;
        }
      }
      if (!under) {
        continue;
      }
      ++stats_.uploads_under_waiting;
      if (!upload_spans_.empty() && upload_spans_.back().last + 1 == page) {
        upload_spans_.back().last = page;
      } else {
        upload_spans_.push_back(PageSpan{page, page});
      }
    }
    if (delay_ > 0 && !upload_spans_.empty()) {
      FlushFor(list, FlushReason::kUpload, upload_spans_.data(), upload_spans_.size());
    }
  }
  order_timed.Stop();
  if (table_dirty_) {
    UploadTable(list);
  }
  UploadPages(list, pages_);

  EncodePush push{};
  push.mode = copy.mode;
  if (from_edram) {
    push.source = copy.source_slot;
    push.stencil = copy.stencil_slot;
    push.offset_x = copy.offset_x;
    push.offset_y = copy.offset_y;
    push.samples = copy.samples;
  } else {
    push.source = copy.product_slot;
  }
  if (copy.from_product) {
    // At a fractional scale the product pixel that holds a texel's depth sample depends on
    // the resolve's offset and the half-pixel fill (resolve_memory_cs.hlsl, kModeDepthRaw8888);
    // a whole scale does not read them.
    push.offset_x = copy.offset_x;
    push.offset_y = copy.offset_y;
  }
  push.level = copy.level;
  push.resolution_scale = copy.resolution_scale.n;
  push.fill = copy.fill;
  push.address = storage.address;
  push.pitch = pitch;
  push.layout = LayoutBits(source, bpb_log2);
  push.tail = (source.offset_x & 0xFFFFu) | (source.offset_y << 16);
  push.rect0 = (uint32_t(copy.x0) & 0xFFFFu) | (uint32_t(copy.y0) << 16);
  push.rect1 = (uint32_t(copy.x1) & 0xFFFFu) | (uint32_t(copy.y1) << 16);
  // The first dword group starts at a storage x that is a multiple of the
  // group: 4 blocks at 8 bpp, 2 at 16, 1 otherwise.
  const int32_t group = bpb_log2 >= 2 ? 1 : int32_t(4u >> bpb_log2);
  push.group_x0 = ((copy.x0 + int32_t(source.offset_x)) & ~(group - 1)) - int32_t(source.offset_x);
  const uint32_t groups_x =
      (uint32_t(copy.x1 - push.group_x0) + uint32_t(group) - 1) / uint32_t(group);
  const uint32_t dispatch_x = (groups_x + 7) / 8;
  const uint32_t dispatch_y = (uint32_t(copy.y1 - copy.y0) + 7) / 8;
  if (check_) {
    // The reference pool gets the bytes now, whatever the delay does with the real one. A depth
    // copy that the real encode takes from its product (from_product) goes into the reference as
    // before: at once, from the EDRAM planes, by the depth shader -- so the check compares the
    // product-based encode with the old one.
    EncodePush reference = push;
    if (copy.from_product) {
      reference.source = copy.source_slot;
      reference.stencil = copy.stencil_slot;
      reference.offset_x = copy.offset_x;
      reference.offset_y = copy.offset_y;
      reference.samples = copy.samples;
    }
    CheckEncodeReference(list, &reference, uint32_t(sizeof(reference)),
                         copy.depth ? (copy.msaa ? 2u : 1u) : 0u, dispatch_x, dispatch_y);
  }
  if (from_edram) {
    if (in_pass) {
      // The dwords are stored by the pixel shader of the pass that follows, from the
      // invocation that loaded each guest texel's sample: the same address, endian and
      // rectangle.
      PoolBarrier(list, PoolAccess::kGraphicsWrite);
      fused->address = push.address;
      fused->pitch = push.pitch;
      fused->layout = push.layout;
      fused->tail = push.tail;
      fused->rect0 = push.rect0;
      fused->rect1 = push.rect1;
      fused->whole = copy.resolution_scale.n / Scale::kDenominator;
      fused->offset_x = copy.offset_x;
      fused->offset_y = copy.offset_y;
      fused->scale_n = copy.resolution_scale.n;
    } else {
      PoolBarrier(list, PoolAccess::kComputeWrite);
      list->setComputePipelineLayout(encode_layout_.get());
      for (uint32_t set = 0; set < 4; ++set) {
        list->setComputeDescriptorSet(heap_->texture_set(), set);
      }
      list->setComputeDescriptorSet(encode_set_.get(), 4);
      list->setPipeline(encode_pipelines_[copy.msaa ? 2 : 1].get());
      list->setComputePushConstants(0, &push, 0, sizeof(push));
      list->dispatch(dispatch_x, dispatch_y, 1);
    }
  } else {
    // The product keeps these texels until a resolve writes the level again
    // (BeforeResolve): the dispatch joins the batch.
    Pending p;
    p.key = key;
    p.level = copy.level;
    p.x0 = copy.x0;
    p.y0 = copy.y0;
    p.x1 = copy.x1;
    p.y1 = copy.y1;
    p.first_page = low_page;
    p.last_page = high_page;
    p.groups_x = dispatch_x;
    p.groups_y = dispatch_y;
    p.frame = frame_;
    p.from_product = copy.from_product;
    static_assert(sizeof(p.push) == sizeof(push));
    std::memcpy(p.push.data(), &push, sizeof(push));
    if (check_) {
      // The ledger: this write into the product, numbered after the waiting ones.
      p.check_serial = ++check_serial_;
      CheckWrite w;
      w.key = key;
      w.level = copy.level;
      w.x0 = copy.x0;
      w.y0 = copy.y0;
      w.x1 = copy.x1;
      w.y1 = copy.y1;
      w.serial = p.check_serial;
      w.frame = frame_;
      check_writes_.push_back(w);
    }
    pending_.push_back(p);
  }

  // Every page written: the resolve's bytes are there and not in guest
  // memory; a page written whole, or uploaded first, holds the console's bytes.
  uint32_t writer = 0;
  if (const auto known = writer_key_index_.find(key); known != writer_key_index_.end()) {
    writer = known->second;
  } else {
    writer = uint32_t(writer_keys_.size());
    writer_keys_.push_back(key);
    writer_key_index_.emplace(key, writer);
  }
  pages_.clear();
  cpu_timing::Scope mark_timed(cpu_timing::Section::kEncodeMark);
  for (uint32_t i = 0; i < page_span; ++i) {
    if (!touched_[i].first) {
      continue;
    }
    const uint32_t page = first_page + i;
    uint8_t& flags = page_flags_[page];
    if (touched_[i].second >= kPageBytes) {
      // Written whole: the console's bytes, and only this copy's (an
      // inherited one marks them again, MarkInherited).
      flags = uint8_t((flags | kValid) & ~kInherited);
    }
    flags |= kNewer;
    page_sequence_[page] = ++sequence_;
    page_writer_[page] = uint8_t(key.format);
    page_writer_key_[page] = writer;
    page_writer_frame_[page] = uint32_t(frame_);
    newer_low_page_ = std::min(newer_low_page_, page);
    newer_high_page_ = std::max(newer_high_page_, page);
    pages_.push_back(page);
  }
  mark_timed.Stop();
  ArmPages(pages_);
  TouchDecoded(storage.address, uint32_t(std::min<uint64_t>(storage.extent, UINT32_MAX)), false);
  ++stats_.encodes;
  stats_.depth_product_encodes += copy.from_product;
  stats_.fused_encodes += in_pass;
  stats_.encoded_bytes += (uint64_t(copy.x1 - copy.x0) * uint64_t(copy.y1 - copy.y0)) << bpb_log2;
  if (TraceVinylKey(key)) {
    REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} encode-rec key={} level={} rect=({},{})-({},{}) pending={} delay={} pages={}-{}",
                frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                larecomp::vinyl_trace::NowMs(), key.Describe(), copy.level, copy.x0, copy.y0,
                copy.x1, copy.y1, pending_.size(), delay_, low_page, high_page);
  }
  return true;
}

void ResolveMemory::BeforeResolve(plume::RenderCommandList* list, const TextureKey& key,
                                  uint32_t level, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kResolveBefore);
  if (counters_ && !last_batch_.empty()) {
    // The count of the last end-of-frame batch's encodes that a resolve of
    // the next frame writes again whole.
    size_t kept = 0;
    for (size_t i = 0; i < last_batch_.size(); ++i) {
      const Recorded& r = last_batch_[i];
      if (r.level == level && r.key == key && x0 <= r.x0 && y0 <= r.y0 && x1 >= r.x1 &&
          y1 >= r.y1) {
        ++stats_.rewritten_next_frame;
        continue;
      }
      last_batch_[kept++] = r;
    }
    last_batch_.resize(kept);
  }
  bool overlap = false;
  size_t kept = 0;
  for (size_t i = 0; i < pending_.size(); ++i) {
    const Pending& p = pending_[i];
    if (p.level == level && p.key == key && x0 < p.x1 && p.x0 < x1 && y0 < p.y1 && p.y0 < y1) {
      if (x0 <= p.x0 && y0 <= p.y0 && x1 >= p.x1 && y1 >= p.y1) {
        // Every byte it would write, the new resolve writes again, later.
        if (TraceVinylKey(p.key)) {
          REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} encode-drop key={} level={} rect=({},{})-({},{}) replaced_by=({},{})-({},{})",
                      frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                      larecomp::vinyl_trace::NowMs(), p.key.Describe(), p.level, p.x0, p.y0, p.x1,
                      p.y1, x0, y0, x1, y1);
        }
        ++stats_.encodes_dropped;
        stats_.depth_product_dropped += p.from_product;
        if (check_) {
          CheckNoteDropped(p);
        }
        continue;
      }
      overlap = true;
    }
    pending_[kept++] = pending_[i];
  }
  pending_.resize(kept);
  if (overlap && !counters_) {
    // The product is about to lose texels a waiting encode still has to read.
    if (TraceVinylKey(key)) {
      REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} resolve-overlap key={} level={} rect=({},{})-({},{})",
                  frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                  larecomp::vinyl_trace::NowMs(), key.Describe(), level, x0, y0, x1, y1);
    }
    Record(list, FlushReason::kResolveOverlap, SIZE_MAX, true);
  } else if (overlap) {
    // The product is about to lose texels a waiting encode still has to read.
    if (TraceVinylKey(key)) {
      REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} resolve-overlap key={} level={} rect=({},{})-({},{})",
                  frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                  larecomp::vinyl_trace::NowMs(), key.Describe(), level, x0, y0, x1, y1);
    }
    const size_t needed = Choose([&](const Pending& p) {
      return p.level == level && p.key == key && x0 < p.x1 && p.x0 < x1 && y0 < p.y1 && p.y0 < y1;
    });
    Record(list, FlushReason::kResolveOverlap, needed, delay_ == 0);
  }
}

bool ResolveMemory::Waiting(const TextureKey& key) const {
  for (const Pending& p : pending_) {
    if (p.key == key) {
      return true;
    }
  }
  return false;
}

template <typename Seed>
size_t ResolveMemory::Choose(Seed&& seed) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kBatchChoose);
  chosen_.assign(pending_.size(), 0);
  choose_spans_.clear();
  size_t count = 0;
  // Newest first: an older encode over a chosen one's pages runs before it.
  for (size_t i = pending_.size(); i-- > 0;) {
    const Pending& p = pending_[i];
    bool pick = seed(p);
    for (size_t s = 0; !pick && s < choose_spans_.size(); ++s) {
      pick = p.first_page <= choose_spans_[s].last && choose_spans_[s].first <= p.last_page;
    }
    if (pick) {
      chosen_[i] = 1;
      ++count;
      choose_spans_.push_back({p.first_page, p.last_page});
    }
  }
  return count;
}

void ResolveMemory::Flush(plume::RenderCommandList* list, FlushReason reason) {
  // Check mode: every kCheckSweepFrames-th end of frame records all the waiting encodes, then
  // compares every valid page of the pool with the reference (CheckSweep below).
  const bool sweep = check_ && list && reason == FlushReason::kEndOfFrame &&
                     frame_ % kCheckSweepFrames == 0;
  if (reason == FlushReason::kEndOfFrame && delay_ > 0 && !sweep) {
    // The ones that waited `delay_` frames: a prefix of the list (it is in the
    // order they were made), so every older one over their pages comes along.
    Choose([&](const Pending& p) { return p.frame + delay_ <= frame_; });
    Record(list, reason, SIZE_MAX, false);
  } else {
    Record(list, reason, SIZE_MAX, true);
  }
  if (reason == FlushReason::kEndOfFrame) {
    stats_.waiting_sum += pending_.size();
    stats_.waiting_max = std::max<uint64_t>(stats_.waiting_max, pending_.size());
  }
  if (check_ && reason == FlushReason::kEndOfFrame) {
    CheckTrimWrites();
    if (sweep) {
      CheckSweep(list);
    }
  }
}

void ResolveMemory::FlushFor(plume::RenderCommandList* list, FlushReason reason,
                             const PageSpan* spans, size_t count) {
  if (pending_.empty() || !list) {
    return;
  }
  if (!counters_) {
    // mcla_gpu_work_17oct off: the whole batch, uncounted, as before 17/10.
    Record(list, reason, SIZE_MAX, true);
    return;
  }
  const size_t needed = Choose([&](const Pending& p) {
    for (size_t i = 0; i < count; ++i) {
      if (p.first_page <= spans[i].last && spans[i].first <= p.last_page) {
        return true;
      }
    }
    return false;
  });
  Record(list, reason, needed, delay_ == 0);
}

void ResolveMemory::FlushForLock(plume::RenderCommandList* list, uint32_t address, uint32_t size) {
  if (size == 0) {
    Flush(list, FlushReason::kLock);
    return;
  }
  // The locked pages, and the pages WriteBack reads ahead of their own lock in the
  // same copy: the encodes over them are recorded before it.
  lock_spans_.clear();
  lock_spans_.push_back(PageSpan{address >> kPageShift,
                                 uint32_t((uint64_t(address) + size - 1) >> kPageShift)});
  lock_spans_.insert(lock_spans_.end(), ahead_spans_.begin(), ahead_spans_.end());
  FlushFor(list, FlushReason::kLock, lock_spans_.data(), lock_spans_.size());
}

void ResolveMemory::Record(plume::RenderCommandList* list, FlushReason reason, size_t needed,
                           bool all) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kBatchRecord);
  const auto recorded = [&](size_t i) { return all || chosen_[i] != 0; };
  if (reason == FlushReason::kEndOfFrame && counters_) {
    // For the count of the ones the next frame writes again (BeforeResolve).
    last_batch_.clear();
    for (size_t i = 0; i < pending_.size(); ++i) {
      if (recorded(i)) {
        const Pending& p = pending_[i];
        last_batch_.push_back({p.key, p.level, p.x0, p.y0, p.x1, p.y1});
      }
    }
  }
  if (pending_.empty() || !list) {
    return;
  }
  size_t count = pending_.size();
  if (!all) {
    count = 0;
    for (size_t i = 0; i < pending_.size(); ++i) {
      count += chosen_[i] != 0;
    }
  }
  if (count == 0) {
    return;
  }
  const size_t r = size_t(reason);
  ++stats_.batches_by[r];
  stats_.recorded_by[r] += count;
  if (needed != SIZE_MAX) {
    stats_.needed_by[r] += needed;
  }
  // The end-of-frame batch has Scene's mark; the others are timed apart from
  // what they come before.
  const bool mark_pass =
      pass_timing_ && pass_timing_->records_labels() && reason != FlushReason::kEndOfFrame;
  if (mark_pass) {
    pass_timing_->Mark(list, kBatchLabels[r]);
  }
  ++stats_.flushes;
  PoolBarrier(list, PoolAccess::kComputeWrite);
  list->setComputePipelineLayout(encode_layout_.get());
  for (uint32_t set = 0; set < 4; ++set) {
    list->setComputeDescriptorSet(heap_->texture_set(), set);
  }
  list->setComputeDescriptorSet(encode_set_.get(), 4);
  list->setPipeline(encode_pipelines_[0].get());
  wave_.clear();
  size_t kept = 0;
  for (size_t i = 0; i < pending_.size(); ++i) {
    if (!recorded(i)) {
      // Waits on, in its place in the order.
      if (kept != i) {
        pending_[kept] = pending_[i];
      }
      ++kept;
      continue;
    }
    const Pending& p = pending_[i];
    if (TraceVinylKey(p.key)) {
      REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} encode-run key={} level={} rect=({},{})-({},{}) reason={} made_f={} gate={}/{}",
                  frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                  larecomp::vinyl_trace::NowMs(), p.key.Describe(), p.level, p.x0, p.y0, p.x1,
                  p.y1, kReasonNames[r], p.frame, p.groups_x, p.groups_y);
    }
    if (check_) {
      CheckNoteRecorded(p, reason);
    }
    // Encodes over the same pages keep the order the resolves had.
    bool overlaps = false;
    for (const auto& range : wave_) {
      if (p.first_page <= range.second && range.first <= p.last_page) {
        overlaps = true;
        break;
      }
    }
    if (overlaps) {
      PoolBarrier(list, PoolAccess::kComputeWrite);
      wave_.clear();
      ++stats_.waves;
    }
    wave_.emplace_back(p.first_page, p.last_page);
    list->setComputePushConstants(0, p.push.data(), 0, uint32_t(sizeof(p.push)));
    list->dispatch(p.groups_x, p.groups_y, 1);
  }
  pending_.resize(kept);
  if (mark_pass && reason == FlushReason::kDepthEncode) {
    pass_timing_->Mark(list, "resolve memory encode (depth)");
  }
}

// ---------------------------------------------------------------------------
// decode
// ---------------------------------------------------------------------------

void ResolveMemory::GuestRanges(const TextureKey& key, uint32_t ranges[2][2]) {
  if (ranges_memo_.empty()) {
    ranges_memo_.resize(kRangesMemoEntries);
  }
  uint32_t h = key.base_page * 0x9E3779B1u;
  h ^= key.mip_page * 0x85EBCA6Bu;
  h ^= (uint32_t(key.width) | uint32_t(key.height) << 16) * 0xC2B2AE35u;
  h ^= (uint32_t(key.pitch) | uint32_t(key.format) << 16 | uint32_t(key.mip_max_level) << 24) *
       0x27D4EB2Fu;
  h ^= h >> 15;
  RangesMemo& memo = ranges_memo_[h & (kRangesMemoEntries - 1)];
  if (!memo.valid || !(memo.key == key)) {
    const cpu_timing::Scope cpu_scope(cpu_timing::Section::kHoldsLayout);
    memo.key = key;
    TextureGuestRanges(key, memo.ranges);
    memo.valid = true;
  }
  std::memcpy(ranges, memo.ranges, sizeof(memo.ranges));
}

bool ResolveMemory::Holds(const TextureKey& key) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kHolds);
  ++stats_.holds_checks;
  if (newer_low_page_ > newer_high_page_) {
    return false;
  }
  // A range that starts above the highest page ever marked newer reaches none, whatever its
  // length: the layout is not needed. (The same ranges TextureGuestRanges names: the base when
  // there is a base page, the mips when there is a mip page and a level above the base.)
  const bool base_in_reach =
      key.base_page != 0 && ((key.base_page << kPageShift) >> kPageShift) <= newer_high_page_;
  const bool mips_in_reach = key.mip_page != 0 && key.mip_max_level > 0 &&
                             ((key.mip_page << kPageShift) >> kPageShift) <= newer_high_page_;
  if (!base_in_reach && !mips_in_reach) {
    return false;
  }
  uint32_t ranges[2][2];
  GuestRanges(key, ranges);
  for (const auto& r : ranges) {
    if (!r[1]) {
      continue;
    }
    const uint32_t first = std::max(r[0] >> kPageShift, newer_low_page_);
    const uint32_t last = std::min(
        uint32_t((uint64_t(r[0]) + r[1] - 1) >> kPageShift), std::min(newer_high_page_, kPageCount - 1));
    for (uint32_t page = first; page <= last; ++page) {
      if (page_flags_[page] & kNewer) {
        return true;
      }
    }
  }
  return false;
}

bool ResolveMemory::HoldsRange(uint32_t address, uint32_t length) const {
  if (length == 0 || newer_low_page_ > newer_high_page_) {
    return false;
  }
  const uint32_t first = std::max(address >> kPageShift, newer_low_page_);
  const uint32_t last = std::min(uint32_t((uint64_t(address) + length - 1) >> kPageShift),
                                 std::min(newer_high_page_, kPageCount - 1));
  for (uint32_t page = first; page <= last; ++page) {
    if (page_flags_[page] & kNewer) {
      return true;
    }
  }
  return false;
}

ResolveMemory::VertexChunk* ResolveMemory::VertexChunkFor(uint64_t bytes) {
  std::vector<VertexChunk>& chunks = vertex_chunks_[slot_];
  for (VertexChunk& c : chunks) {
    const uint64_t offset = (c.used + kVertexCopyAlignment - 1) & ~(kVertexCopyAlignment - 1);
    if (offset + bytes <= c.size) {
      return &c;
    }
  }
  VertexChunk fresh;
  fresh.size = std::max(kVertexChunkBytes, (bytes + kVertexChunkBytes - 1) & ~(kVertexChunkBytes - 1));
  fresh.buffer = device_->CreateBuffer(
      plume::RenderBufferDesc::DefaultBuffer(
          fresh.size, plume::RenderBufferFlag::VERTEX | plume::RenderBufferFlag::STORAGE |
                          plume::RenderBufferFlag::UNORDERED_ACCESS),
      "resolve memory vertex streams");
  if (fresh.buffer) {
    fresh.set = device_->CreateDescriptorSet(vertex_set_builder_, 1, 0,
                                             "resolve memory vertex streams set");
  }
  if (!fresh.buffer || !fresh.set) {
    Fail("the vertex copies' destination could not be made",
         std::format("{} bytes", fresh.size));
    return nullptr;
  }
  fresh.set->setBuffer(vertex_buffer_index_, fresh.buffer.get(), fresh.size);
  chunks.push_back(std::move(fresh));
  return &chunks.back();
}

bool ResolveMemory::CopyVertices(const VertexCopy& c, plume::RenderCommandList* list,
                                 plume::RenderBufferReference* out, std::string* why) {
  ++stats_.vertex_copies;
  const auto failed = [&](std::string text) {
    *why = std::move(text);
    ++stats_.vertex_copy_failures;
    return false;
  };
  if (!list || !vertex_pipeline_) {
    return failed("no command list or no pipeline");
  }
  if (c.stride == 0 || (c.stride & 3u) != 0 || c.stride > kMaxVertexCopyStride ||
      (c.address & 3u) != 0) {
    return failed(std::format("stride {} at {:08X}", c.stride, c.address));
  }
  const uint64_t bytes = uint64_t(c.vertices) * c.stride;
  const uint64_t threads = bytes / 4;
  if (bytes == 0 || (threads + 63) / 64 > 65535) {
    return failed(std::format("{} vertices of {} bytes", c.vertices, c.stride));
  }
  // The source vertices the dispatch reads; their pages must hold the
  // console's bytes (the ones not valid come from guest memory).
  pages_.clear();
  PageSpan source_span;
  size_t source_spans = 0;
  if (c.sources != 0) {
    const uint32_t first_source = c.fold ? c.first / 4 : c.first;
    const uint32_t last_wanted = c.fold ? (c.first + c.vertices - 1) / 4 : c.first + c.vertices - 1;
    const uint32_t last_source = std::min(last_wanted, c.sources - 1);
    if (first_source <= last_source) {
      const uint64_t start = uint64_t(c.address) + uint64_t(first_source) * c.stride;
      const uint64_t end = uint64_t(c.address) + uint64_t(last_source + 1) * c.stride;
      const uint32_t first_page = uint32_t(start >> kPageShift);
      const uint32_t last_page = std::min(uint32_t((end - 1) >> kPageShift), kPageCount - 1);
      for (uint32_t page = first_page; page <= last_page; ++page) {
        if (!(page_flags_[page] & kValid)) {
          pages_.push_back(page);
        }
      }
      source_span = PageSpan{first_page, last_page};
      source_spans = 1;
    }
  }
  VertexChunk* chunk = VertexChunkFor(bytes);
  if (!chunk) {
    return failed("no destination");
  }
  // Encodes still waiting write the bytes this reads.
  FlushFor(list, FlushReason::kVertexCopy, &source_span, source_spans);
  if (pass_timing_ && pass_timing_->records_labels()) {
    pass_timing_->Mark(list, "resolve memory vertex copy");
  }
  for (uint32_t page : pages_) {
    if (!EnsureChunk(list, page >> (kChunkShift - kPageShift))) {
      return failed("no pool chunk for the stream's pages");
    }
  }
  if (table_dirty_) {
    UploadTable(list);
  }
  UploadPages(list, pages_);
  ArmPages(pages_);
  if (check_ && source_spans != 0) {
    CheckReader(list, kCheckVertex,
                std::format("vertex copy {:#010x} stride {} first {} x {} vertices{}", c.address,
                            c.stride, c.first, c.vertices, c.fold ? " (fold)" : ""),
                &source_span, source_spans);
  }
  PoolBarrier(list, PoolAccess::kComputeRead);

  const uint64_t offset =
      (chunk->used + kVertexCopyAlignment - 1) & ~(kVertexCopyAlignment - 1);
  chunk->used = offset + bytes;
  list->barriers(plume::RenderBarrierStage::COMPUTE,
                 plume::RenderBufferBarrier(chunk->buffer.get(), plume::RenderBufferAccess::WRITE));
  list->setComputePipelineLayout(vertex_layout_.get());
  list->setComputeDescriptorSet(decode_set_.get(), 0);
  list->setComputeDescriptorSet(chunk->set.get(), 1);
  list->setPipeline(vertex_pipeline_.get());
  VertexPush push{};
  push.address = c.address;
  push.stride = c.stride;
  push.first = c.first;
  push.vertices = c.vertices;
  push.sources = c.sources;
  push.flags = c.fold ? 1u : 0u;
  push.dst_offset = uint32_t(offset);
  for (uint32_t i = 0; i < 4; ++i) {
    push.modes[i] = c.modes[i];
  }
  list->setComputePushConstants(0, &push, 0, sizeof(push));
  list->dispatch(uint32_t((threads + 63) / 64), 1, 1);
  list->barriers(plume::RenderBarrierStage::GRAPHICS,
                 plume::RenderBufferBarrier(chunk->buffer.get(), plume::RenderBufferAccess::READ));
  *out = plume::RenderBufferReference(chunk->buffer.get(), offset);
  stats_.vertex_copy_bytes += bytes;
  return true;
}

plume::RenderPipeline* ResolveMemory::DecodePipeline(plume::RenderFormat format) {
  const uint32_t id = uint32_t(format);
  auto it = decode_pipelines_.find(id);
  if (it != decode_pipelines_.end()) {
    return it->second.get();
  }
  // Made ahead when listed; a format nobody listed is made here.
  std::unique_ptr<plume::RenderPipeline> pipeline = passes_->precache().Acquire(
      HostPrecache::Key(HostPrecache::kResolveDecode, id), DecodePipelineName(format),
      [&] { return MakeDecodePipeline(format); });
  plume::RenderPipeline* raw = pipeline.get();
  decode_pipelines_.emplace(id, std::move(pipeline));
  return raw;
}

std::unique_ptr<plume::RenderPipeline> ResolveMemory::MakeDecodePipeline(
    plume::RenderFormat format) {
  const std::string name = DecodePipelineName(format);
  return passes_->CreatePipeline(*decode_layout_, *decode_shader_, format, name.c_str());
}

plume::RenderPipeline* ResolveMemory::FusedPipeline(bool msaa, plume::RenderFormat format,
                                                    bool fractional) {
  if (!fused_layout_ || !fused_shaders_[fractional][msaa]) {
    return nullptr;
  }
  const uint32_t id = FusedKeyOf(msaa, format, fractional);
  auto it = fused_pipelines_.find(id);
  if (it != fused_pipelines_.end()) {
    return it->second.get();
  }
  // Made ahead when listed; a format nobody listed is made here.
  std::unique_ptr<plume::RenderPipeline> pipeline = passes_->precache().Acquire(
      HostPrecache::Key(HostPrecache::kResolveFused, id),
      FusedPipelineName(msaa, format, fractional),
      [&] { return MakeFusedPipeline(msaa, format, fractional); });
  plume::RenderPipeline* raw = pipeline.get();
  fused_pipelines_.emplace(id, std::move(pipeline));
  return raw;
}

std::unique_ptr<plume::RenderPipeline> ResolveMemory::MakeFusedPipeline(
    bool msaa, plume::RenderFormat format, bool fractional) {
  const std::string name = FusedPipelineName(msaa, format, fractional);
  return passes_->CreatePipeline(*fused_layout_, *fused_shaders_[fractional][msaa], format,
                                 name.c_str());
}

void ResolveMemory::ListFractionalPrecache() {
  if (!fused_layout_) {
    return;
  }
  for (const bool msaa : {true, false}) {
    if (!fused_shaders_[1][msaa]) {
      continue;
    }
    passes_->precache().Add(
        HostPrecache::Key(HostPrecache::kResolveFused,
                          FusedKeyOf(msaa, plume::RenderFormat::R32_FLOAT, true)),
        FusedPipelineName(msaa, plume::RenderFormat::R32_FLOAT, true), [this, msaa] {
          return MakeFusedPipeline(msaa, plume::RenderFormat::R32_FLOAT, true);
        });
  }
}

void ResolveMemory::BindFused(plume::RenderCommandList* list) {
  list->setGraphicsPipelineLayout(fused_layout_.get());
  for (uint32_t set = 0; set < 4; ++set) {
    list->setGraphicsDescriptorSet(heap_->texture_set(), set);
  }
  list->setGraphicsDescriptorSet(encode_set_.get(), 4);
}

ResolveMemory::BindResult ResolveMemory::Bind(const TextureKey& key, uint16_t host_swizzle,
                                              plume::RenderCommandList* list, uint32_t* slot,
                                              bool* state_changed, std::string* why) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kMemoryBind);
  ++stats_.binds;
  *state_changed = false;
  uint32_t kind = 0;
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  if (!DecodeOf(key, &kind, &format, why)) {
    ++stats_.bind_unsupported;
    return BindResult::kUnsupported;
  }
  if (!list) {
    *why = "no command list to decode with";
    ++stats_.bind_failures;
    return BindResult::kFailed;
  }
  auto it = decoded_.find(key);
  Decoded* d = it != decoded_.end() ? it->second.get() : nullptr;
  if (!d) {
    auto fresh = std::make_unique<Decoded>();
    fresh->key = key;
    fresh->format = format;
    fresh->kind = kind;
    // The name is built only where a tool can read it (Device::object_names).
    const std::string name = device_->object_names()
                                 ? std::format("resolve memory texture {}", key.Describe())
                                 : std::string();
    fresh->texture = device_->CreateTexture(
        plume::RenderTextureDesc::Texture2D(key.width, key.height, key.levels(), format,
                                            plume::RenderTextureFlag::RENDER_TARGET),
        name.empty() ? nullptr : name.c_str());
    if (!fresh->texture) {
      *why = std::format("{} {}x{} with {} levels", format::PlumeFormatName(format), key.width,
                         key.height, key.levels());
      ++stats_.bind_failures;
      return BindResult::kFailed;
    }
    fresh->level_views.resize(key.levels());
    fresh->level_framebuffers.resize(key.levels());
    for (uint32_t level = 0; level < key.levels(); ++level) {
      plume::RenderTextureViewDesc view = plume::RenderTextureViewDesc::Texture2D(format);
      view.mipSlice = level;
      view.mipLevels = 1;
      fresh->level_views[level] =
          device_->CreateTextureView(*fresh->texture, view, "resolve memory level view");
      const plume::RenderTexture* textures[1] = {fresh->texture.get()};
      const plume::RenderTextureView* views[1] = {fresh->level_views[level].get()};
      plume::RenderFramebufferDesc desc(textures, 1);
      desc.colorAttachmentViews = views;
      if (fresh->level_views[level]) {
        fresh->level_framebuffers[level] =
            device_->CreateFramebuffer(desc, "resolve memory level framebuffer");
      }
      if (!fresh->level_framebuffers[level]) {
        *why = std::format("the render target of level {}", level);
        ++stats_.bind_failures;
        return BindResult::kFailed;
      }
    }
    // Every level cleared before the first use: a render target in an unzeroed
    // heap must be (D3D12 debug layer id 1422), and a level without storage
    // (the base of a mips-only key) is never drawn.
    list->barriers(plume::RenderBarrierStage::GRAPHICS,
                   plume::RenderTextureBarrier(fresh->texture.get(),
                                               plume::RenderTextureLayout::COLOR_WRITE));
    fresh->layout = plume::RenderTextureLayout::COLOR_WRITE;
    for (uint32_t level = 0; level < key.levels(); ++level) {
      list->setFramebuffer(fresh->level_framebuffers[level].get());
      list->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
    }
    list->setFramebuffer(nullptr);
    *state_changed = true;
    GuestRanges(key, fresh->ranges);
    // Stored before anything points at it: when the map already holds the key (the lookup above missed, so it should not), that
    // entry is the answer and this one is dropped, not yet registered in the region index (cache_insert.h).
    bool stored = false;
    d = cache_insert::Held(decoded_, key, std::move(fresh), &stored);
    for (uint32_t i = 0; stored && i < 2; ++i) {
      if (!d->ranges[i][1]) {
        continue;
      }
      RegionIndex::Id id = decoded_regions_.Find(d->ranges[i][0], d->ranges[i][1]);
      if (id == RegionIndex::kNone) {
        id = decoded_regions_.Insert(d->ranges[i][0], d->ranges[i][1]);
      }
      if (decoded_owners_.size() < decoded_regions_.id_bound()) {
        decoded_owners_.resize(decoded_regions_.id_bound());
      }
      decoded_owners_[id].push_back(d);
      d->region_ids[i] = id;
    }
  }
  d->last_frame = frame_;

  // The pages of its range: the ones not valid come from guest memory first,
  // and the newest write says whether the texture is current. The formats of
  // the resolves that wrote them last, for the report below.
  pages_.clear();
  uint64_t newest = 0;
  uint64_t writers = 0;
  // The last writers of its pages (destination, frames ago), for the report.
  uint32_t writer_list[4] = {};
  uint32_t writer_age[4] = {};
  uint32_t writer_count = 0;
  uint32_t inherited_pages = 0;
  for (const auto& r : d->ranges) {
    if (!r[1]) {
      continue;
    }
    const uint32_t first = r[0] >> kPageShift;
    const uint32_t last = std::min(uint32_t((uint64_t(r[0]) + r[1] - 1) >> kPageShift),
                                   kPageCount - 1);
    for (uint32_t page = first; page <= last; ++page) {
      if (!(page_flags_[page] & kValid)) {
        pages_.push_back(page);
      }
      if (reach_) {
        inherited_pages += (page_flags_[page] & kInherited) != 0;
      }
      newest = std::max(newest, page_sequence_[page]);
      if ((page_flags_[page] & kNewer) && page_writer_[page] != 0xFF) {
        writers |= uint64_t(1) << (page_writer_[page] & 63);
        const uint32_t w = page_writer_key_[page];
        bool seen = false;
        for (uint32_t i = 0; i < writer_count; ++i) {
          seen |= writer_list[i] == w;
        }
        if (!seen && writer_count < 4) {
          writer_list[writer_count] = w;
          writer_age[writer_count] = uint32_t(frame_) - page_writer_frame_[page];
          ++writer_count;
        }
      }
    }
  }
  if (inherited_pages != 0) {
    // Reach: pages an inherited resolve wrote.
    edram_->NoteReach(EdramTargets::Reach::kDecode, TextureKeyHash{}(key), [&] {
      return std::format("{} reads {} page(s) an inherited resolve wrote", key.Describe(),
                         inherited_pages);
    });
  }
  if (decode_logged_.size() < 32 &&
      std::find(decode_logged_.begin(), decode_logged_.end(), key) == decode_logged_.end()) {
    // The first decode of each key, with the formats of the resolves whose
    // bytes it reads. Another format's bytes are read in this texture's
    // format, as the console reads them -- a float16 read as 8888, for one,
    // comes out green.
    decode_logged_.push_back(key);
    std::string names;
    for (uint32_t f = 0; f < 64; ++f) {
      if ((writers >> f) & 1) {
        names += std::format("{}{}", names.empty() ? "" : ", ", format::TextureHost(f).guest_name);
      }
    }
    for (uint32_t i = 0; i < writer_count; ++i) {
      names += std::format("{} {} ({} frame(s) ago)", i == 0 ? ": the last into" : ";",
                           writer_keys_[writer_list[i]].Describe(), writer_age[i]);
    }
    if ((writers & ~(uint64_t(1) << (key.format & 63))) != 0) {
      REXLOG_WARN("[gpu] resolve memory: {} is decoded from pages that resolves of {} wrote "
                  "last, read as this texture's format (reported once per key)",
                  key.Describe(), names);
    } else {
      REXLOG_INFO("[gpu] resolve memory: {} is decoded from pages that resolves of {} wrote "
                  "last (reported once per key)",
                  key.Describe(), names.empty() ? std::string("none (guest memory)") : names);
    }
  }
  if (d->decoded_sequence != 0 && pages_.empty() && newest <= d->decoded_sequence) {
    *slot = d->views.Slot(*device_, *heap_, *d->texture, d->format, key.levels(), host_swizzle,
                          "resolve memory view");
    return *slot == kInvalidBindlessSlot ? BindResult::kFailed : BindResult::kOk;
  }
  if (watch::Active() && watch::TouchesKey(key)) {
    // who wrote the pages this decode reads, by sixteenths of the
    // base range: the newest page of each slice, its writer and age.
    std::string slices;
    const uint32_t first = d->ranges[0][0] >> kPageShift;
    const uint32_t count = d->ranges[0][1] ? ((d->ranges[0][1] + kPageBytes - 1) >> kPageShift) : 0;
    for (uint32_t s = 0; s < 16 && count != 0; ++s) {
      const uint32_t begin = first + count * s / 16;
      const uint32_t end = std::max(first + count * (s + 1) / 16, begin + 1);
      uint32_t newest_page = begin;
      for (uint32_t page = begin; page < end && page < kPageCount; ++page) {
        if (page_sequence_[page] > page_sequence_[newest_page]) {
          newest_page = page;
        }
      }
      const uint8_t flags = page_flags_[newest_page];
      std::string writer = "guest memory";
      if ((flags & kNewer) && page_writer_[newest_page] != 0xFF) {
        const TextureKey& w = writer_keys_[page_writer_key_[newest_page]];
        writer = std::format("{} {}x{} p{} @{:08x} {}f ago",
                             format::TextureHost(w.format).guest_name, w.width, w.height, w.pitch,
                             w.base_page << kPageShift,
                             uint32_t(frame_) - page_writer_frame_[newest_page]);
      }
      slices += std::format("{}[{}] {}{}", s ? " | " : "", s, writer,
                            (flags & kValid) ? "" : " (not valid)");
    }
    watch::Flush("first decode of the range from the resolve memory");
    watch::Log(std::format("decode {} from the resolve memory: {}", key.Describe(), slices));
    watch::MaybeCapture(watch::Moment::kDecode);
  }
  // Encodes still waiting write the bytes this reads.
  PageSpan read_spans[2];
  size_t read_span_count = 0;
  for (const auto& r : d->ranges) {
    if (r[1]) {
      read_spans[read_span_count++] =
          PageSpan{r[0] >> kPageShift, uint32_t((uint64_t(r[0]) + r[1] - 1) >> kPageShift)};
    }
  }
  FlushFor(list, FlushReason::kDecode, read_spans, read_span_count);
  if (pass_timing_ && pass_timing_->records_labels()) {
    pass_timing_->Mark(list, "resolve memory decode");
  }
  for (uint32_t page : pages_) {
    if (!EnsureChunk(list, page >> (kChunkShift - kPageShift))) {
      *why = "no pool chunk for the texture's pages";
      ++stats_.bind_failures;
      return BindResult::kFailed;
    }
  }
  if (table_dirty_) {
    UploadTable(list);
  }
  UploadPages(list, pages_);
  ArmPages(pages_);
  for (uint32_t page : pages_) {
    newest = std::max(newest, page_sequence_[page]);
  }
  if (check_) {
    CheckReader(list, kCheckDecode, key.Describe(), read_spans, read_span_count);
  }
  PoolBarrier(list, PoolAccess::kGraphicsRead);

  plume::RenderPipeline* pipeline = DecodePipeline(d->format);
  if (!pipeline) {
    *why = "the decode pipeline";
    ++stats_.bind_failures;
    return BindResult::kFailed;
  }
  if (d->layout != plume::RenderTextureLayout::COLOR_WRITE) {
    list->barriers(plume::RenderBarrierStage::GRAPHICS,
                   plume::RenderTextureBarrier(d->texture.get(),
                                               plume::RenderTextureLayout::COLOR_WRITE));
    d->layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  for (uint32_t level = 0; level < key.levels(); ++level) {
    TextureLevelStorage storage;
    cpu_timing::Scope layout_timed(cpu_timing::Section::kLayoutOther);
    const bool have_storage = LevelStorage(key, level, storage);
    layout_timed.Stop();
    if (!have_storage) {
      continue;  // no storage: never sampled (the base of a mips-only key)
    }
    const texture_decode::Source& source = storage.request.source;
    const uint32_t bpb_log2 = BlockLog2(source.bytes_per_block);
    list->setFramebuffer(d->level_framebuffers[level].get());
    list->setGraphicsPipelineLayout(decode_layout_.get());
    list->setGraphicsDescriptorSet(decode_set_.get(), 0);
    list->setPipeline(pipeline);
    const uint32_t width = storage.request.width;
    const uint32_t height = storage.request.height;
    const plume::RenderViewport viewport(0.0f, 0.0f, float(width), float(height));
    list->setViewports(&viewport, 1);
    const plume::RenderRect scissor(0, 0, int32_t(width), int32_t(height));
    list->setScissors(&scissor, 1);
    DecodePush push{};
    push.address = storage.address;
    push.pitch = LevelPitch(source, bpb_log2);
    push.layout = LayoutBits(source, bpb_log2) | (d->kind << 8);
    push.tail = (source.offset_x & 0xFFFFu) | (source.offset_y << 16);
    list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    list->drawInstanced(3, 1, 0, 0);
    ++stats_.decoded_levels;
  }
  list->setFramebuffer(nullptr);
  list->barriers(plume::RenderBarrierStage::GRAPHICS,
                 plume::RenderTextureBarrier(d->texture.get(),
                                             plume::RenderTextureLayout::SHADER_READ));
  d->layout = plume::RenderTextureLayout::SHADER_READ;
  d->decoded_sequence = std::max<uint64_t>(newest, 1);
  d->decoded_frame = frame_;
  *state_changed = true;
  ++stats_.decodes;
  *slot = d->views.Slot(*device_, *heap_, *d->texture, d->format, key.levels(), host_swizzle,
                        "resolve memory view");
  return *slot == kInvalidBindlessSlot ? BindResult::kFailed : BindResult::kOk;
}

// ---------------------------------------------------------------------------
// lock write-back
// ---------------------------------------------------------------------------

plume::RenderCommandSemaphore* ResolveMemory::BatchDoneSemaphore() {
  if (!batch_done_) {
    batch_done_ = device_->device()->createCommandSemaphore();
  }
  return batch_done_.get();
}

bool ResolveMemory::EnsureReadback(uint64_t bytes) {
  if (!readback_list_) {
    readback_list_ = device_->queue()->createCommandList();
    readback_fence_ = device_->device()->createCommandFence();
    if (!readback_list_ || !readback_fence_) {
      readback_list_.reset();
      readback_fence_.reset();
      Fail("the lock write-back's list or fence could not be made", "");
      return false;
    }
  }
  if (bytes > readback_bytes_) {
    // No copy is in flight: every write-back waited for its fence.
    readback_buffer_.reset();
    const uint64_t size = (bytes + (uint64_t(4) << 20) - 1) / (uint64_t(4) << 20) * (uint64_t(4) << 20);
    readback_buffer_ = device_->CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(size),
                                             "resolve memory lock readback");
    if (!readback_buffer_) {
      readback_bytes_ = 0;
      Fail("the lock write-back's readback buffer could not be made", std::format("{} bytes", size));
      return false;
    }
    readback_bytes_ = size;
    if (check_) {
      // The reference's copy of the same pages (check mode).
      readback_ref_buffer_.reset();
      readback_ref_buffer_ = device_->CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(size),
                                                   "resolve memory check readback");
      if (!readback_ref_buffer_) {
        readback_bytes_ = 0;
        Fail("the check's lock readback buffer could not be made",
             std::format("{} bytes", size));
        return false;
      }
    }
  }
  return true;
}

int64_t ResolveMemory::TakeAhead() {
  if (ahead_.empty()) {
    return 0;
  }
  int64_t taken = 0;
  size_t kept = 0;
  for (size_t i = 0; i < pages_.size(); ++i) {
    const uint32_t page = pages_[i];
    const auto it = ahead_.find(page);
    if (it == ahead_.end()) {
      pages_[kept++] = page;
      continue;
    }
    if (it->second.sequence != page_sequence_[page]) {
      // Written since: what the pool holds now is not what was read.
      ahead_.erase(it);
      pages_[kept++] = page;
      continue;
    }
    // The physical view, as below: the watch does not see this write.
    uint8_t* out = memory_->WritablePhysical(page << kPageShift, kPageBytes);
    if (!out) {
      Fail("a locked page that cannot be written", std::format("{:#010x}", page << kPageShift));
      ahead_.erase(it);
      continue;
    }
    std::memcpy(out, it->second.bytes.data(), kPageBytes);
    page_flags_[page] &= uint8_t(~kNewer);
    ahead_.erase(it);
    ++taken;
  }
  pages_.resize(kept);
  stats_.lock_pages_ahead_used += uint64_t(taken);
  return taken;
}

void ResolveMemory::AddAhead(const std::vector<AddressRange>* ranges) {
  ahead_spans_.clear();
  if (!ranges || ranges->empty()) {
    return;
  }
  // pages_ holds the locked pages so far, in ascending order.
  const size_t locked = pages_.size();
  ForgetAhead();
  ahead_pages_.clear();
  for (const AddressRange& range : *ranges) {
    if (range.size == 0) {
      continue;
    }
    const uint32_t first = range.address >> kPageShift;
    if (first >= kPageCount) {
      continue;
    }
    const uint32_t last = std::min(
        uint32_t((uint64_t(range.address) + range.size - 1) >> kPageShift), kPageCount - 1);
    for (uint32_t page = first; page <= last; ++page) {
      // Only pages a lock will have to write back: bytes guest memory lacks, held whole.
      if ((page_flags_[page] & (kNewer | kValid)) != (kNewer | kValid)) {
        continue;
      }
      const auto it = ahead_.find(page);
      if (it != ahead_.end() && it->second.sequence == page_sequence_[page]) {
        continue;
      }
      ahead_pages_.push_back(page);
    }
  }
  std::sort(ahead_pages_.begin(), ahead_pages_.end());
  ahead_pages_.erase(std::unique(ahead_pages_.begin(), ahead_pages_.end()), ahead_pages_.end());
  const size_t room = kMaxAheadPages > ahead_.size() ? kMaxAheadPages - ahead_.size() : 0;
  for (const uint32_t page : ahead_pages_) {
    if (pages_.size() - locked >= room) {
      break;
    }
    if (std::binary_search(pages_.begin(), pages_.begin() + locked, page)) {
      continue;
    }
    pages_.push_back(page);
    if (!ahead_spans_.empty() && ahead_spans_.back().last + 1 == page) {
      ahead_spans_.back().last = page;
    } else {
      ahead_spans_.push_back(PageSpan{page, page});
    }
  }
}

void ResolveMemory::ForgetAhead() {
  for (auto it = ahead_.begin(); it != ahead_.end();) {
    if (it->second.sequence != page_sequence_[it->first] ||
        frame_ - it->second.frame > kAheadFrames) {
      it = ahead_.erase(it);
    } else {
      ++it;
    }
  }
}

int64_t ResolveMemory::WriteBack(uint32_t address, uint32_t size,
                                 const std::function<void()>& submit_recorded,
                                 const std::vector<AddressRange>* read_ahead) {
  Sync();
  if (size == 0) {
    return 0;
  }
  const uint32_t first = address >> kPageShift;
  const uint32_t last =
      std::min(uint32_t((uint64_t(address) + size - 1) >> kPageShift), kPageCount - 1);
  pages_.clear();
  uint32_t inherited_pages = 0;
  for (uint32_t page = first; page <= last; ++page) {
    const uint8_t flags = page_flags_[page];
    if (!(flags & kNewer)) {
      continue;
    }
    if (!(flags & kValid)) {
      // Its bytes outside what the resolves wrote never reached the pool (the
      // guest page could not be read): guest memory keeps them.
      ++stats_.lock_pages_unknown;
      Fail("a locked page the resolve memory does not hold whole",
           std::format("{:#010x}", page << kPageShift));
      continue;
    }
    if (reach_) {
      inherited_pages += (flags & kInherited) != 0;
    }
    pages_.push_back(page);
  }
  if (inherited_pages != 0) {
    // Reach: the CPU gets bytes an inherited resolve wrote.
    edram_->NoteReach(EdramTargets::Reach::kLock, uint64_t(address) << 32 | size, [&] {
      return std::format("{:#010x} +{}: {} page(s) an inherited resolve wrote", address, size,
                         inherited_pages);
    });
  }
  const bool vinyl_lock = larecomp::vinyl_trace::Enabled();
  if (vinyl_lock) {
    REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} wb-begin addr={:#010x}+{} pages={} first={} last={} read_ahead_ranges={}",
                frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                larecomp::vinyl_trace::NowMs(), address, size, pages_.size(), first, last,
                read_ahead ? read_ahead->size() : 0);
  }
  if (pages_.empty()) {
    return 0;
  }
  if (device_->IsLost()) {
    return -1;
  }
  // Pages an earlier lock read ahead need no GPU. When they are all of this lock,
  // nothing is sent to the queue and nothing waited for.
  const bool verify = larecomp::settings::mcla_gpu_lock_ahead_verify.Get();
  const int64_t taken = verify ? 0 : TakeAhead();
  if (vinyl_lock) {
    REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} wb-after-ahead addr={:#010x}+{} taken={} remaining={} verify={}",
                frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                larecomp::vinyl_trace::NowMs(), address, size, taken, pages_.size(), verify);
  }
  if (pages_.empty()) {
    ++stats_.lock_write_backs;
    stats_.locks_without_wait += taken > 0;
    stats_.lock_pages += uint64_t(taken);
    return taken;
  }
  // The copy this lock waits for anyway also takes the pages of the other levels of
  // its texture (the locks that follow).
  const size_t locked = pages_.size();
  AddAhead(read_ahead);
  readback_wait_ = nullptr;
  submit_recorded();
  ahead_spans_.clear();
  if (pages_.size() > locked && !pending_.empty()) {
    // An encode over a page read ahead that is still waiting (the frame had no list to
    // record it in) has not written the page's bytes yet: they are not kept.
    size_t kept = locked;
    for (size_t i = locked; i < pages_.size(); ++i) {
      const uint32_t page = pages_[i];
      bool under = false;
      for (const Pending& p : pending_) {
        if (page >= p.first_page && page <= p.last_page) {
          under = true;
          break;
        }
      }
      if (!under) {
        pages_[kept++] = page;
      }
    }
    pages_.resize(kept);
  }
  if (!EnsureReadback(uint64_t(pages_.size()) * kPageBytes)) {
    return -1;
  }
  plume::RenderCommandList* list = readback_list_.get();
  list->begin();
  PoolBarrier(list, PoolAccess::kCopyRead);
  const bool compare = check_ && ref_pool_ && readback_ref_buffer_;
  if (compare) {
    list->barriers(plume::RenderBarrierStage::COPY,
                   plume::RenderBufferBarrier(ref_pool_.get(), plume::RenderBufferAccess::READ));
  }
  // Runs of pages next to each other in the pool, one copy each.
  size_t run_begin = 0;
  uint64_t run_pool = 0;
  uint32_t run_pages = 0;
  const auto flush = [&]() {
    if (run_pages) {
      list->copyBufferRegion(plume::RenderBufferReference(readback_buffer_.get(),
                                                          uint64_t(run_begin) * kPageBytes),
                             plume::RenderBufferReference(pool_.get(), run_pool),
                             uint64_t(run_pages) * kPageBytes);
      if (compare) {
        list->copyBufferRegion(plume::RenderBufferReference(readback_ref_buffer_.get(),
                                                            uint64_t(run_begin) * kPageBytes),
                               plume::RenderBufferReference(ref_pool_.get(), run_pool),
                               uint64_t(run_pages) * kPageBytes);
      }
    }
  };
  for (size_t i = 0; i < pages_.size(); ++i) {
    const uint32_t page = pages_[i];
    const uint64_t pool = (uint64_t(chunk_slot_[page >> (kChunkShift - kPageShift)])
                           << kChunkShift) |
                          (uint64_t(page & (kPagesPerChunk - 1)) << kPageShift);
    if (run_pages && pool == run_pool + uint64_t(run_pages) * kPageBytes) {
      ++run_pages;
    } else {
      flush();
      run_begin = i;
      run_pool = pool;
      run_pages = 1;
    }
  }
  flush();
  list->end();
  const plume::RenderCommandList* lists[] = {list};
  auto* queue = device_ ? device_->queue() : nullptr;
  if (!queue || !readback_fence_) {
    return -1;
  }
#if defined(LARECOMP_GPU_HAS_METAL)
  if (frames_ && frames_->is_open()) {
    metal_frame_log::Command(frames_->MetalLog(frames_->slot()), list);
  }
#endif
  queue->executeCommandLists(lists, 1, &readback_wait_, readback_wait_ ? 1 : 0, nullptr, 0,
                             readback_fence_.get());
  if (device_->CheckLost("lock write-back")) {
    return -1;
  }
  {
    const ScopedGpuWait wait;
    queue->waitForCommandFence(readback_fence_.get());
  }
  // A native fence wait can return on device loss without completing the copy.
  if (device_->CheckLost("after lock write-back fence wait")) {
    return -1;
  }
  const auto* mapped = static_cast<const uint8_t*>(readback_buffer_->map());
  if (!mapped) {
    Fail("the lock write-back's readback buffer could not be mapped", "");
    return -1;
  }
  if (compare) {
    // The bytes the CPU is about to get against what the encodes wrote at once.
    const auto* reference = static_cast<const uint8_t*>(readback_ref_buffer_->map());
    if (reference) {
      std::vector<CheckPage> pages;
      pages.reserve(pages_.size());
      for (const uint32_t page : pages_) {
        pages.push_back(CheckPageOf(page));
      }
      CheckCompare(kCheckLock, std::format("lock {:#010x} +{}", address, size), frame_, pages,
                   mapped, reference);
      readback_ref_buffer_->unmap();
    } else {
      ++check_stats_.unverified;
    }
  }
  int64_t written = 0;
  if (verify) {
    // The bytes the pool gives now against the ones read ahead for these pages.
    static uint64_t compared = 0, different = 0;
    uint64_t here = 0, here_different = 0;
    for (size_t i = 0; i < locked; ++i) {
      const auto it = ahead_.find(pages_[i]);
      if (it == ahead_.end() || it->second.sequence != page_sequence_[pages_[i]]) {
        continue;
      }
      ++here;
      if (std::memcmp(it->second.bytes.data(), mapped + i * kPageBytes, kPageBytes) != 0) {
        ++here_different;
        if (different + here_different <= 8) {
          REXLOG_ERROR("[gpu] lock read-ahead check: page {:#010x} differs (read ahead at frame "
                       "{}, now frame {})",
                       pages_[i] << kPageShift, it->second.frame, frame_);
        }
      }
      ahead_.erase(it);
    }
    compared += here;
    different += here_different;
    if (here != 0) {
      REXLOG_INFO("[gpu] lock read-ahead check: lock {:#010x} +{}: {} pages kept ahead, {} "
                  "different; total {} compared, {} different",
                  address, size, here, here_different, compared, different);
    }
  }
  for (size_t i = 0; i < pages_.size(); ++i) {
    const uint32_t page = pages_[i];
    if (i >= locked) {
      // Read ahead: kept in host memory until the lock of the page; guest memory and the
      // page's flags stay as they are.
      AheadPage& kept = ahead_[page];
      kept.sequence = page_sequence_[page];
      kept.frame = frame_;
      std::memcpy(kept.bytes.data(), mapped + i * kPageBytes, kPageBytes);
      ++stats_.lock_pages_ahead;
      continue;
    }
    // The physical view: the watch does not see this write, and guest memory
    // now holds what the pool holds.
    uint8_t* out = memory_->WritablePhysical(page << kPageShift, kPageBytes);
    if (!out) {
      Fail("a locked page that cannot be written", std::format("{:#010x}", page << kPageShift));
      continue;
    }
    std::memcpy(out, mapped + i * kPageBytes, kPageBytes);
    page_flags_[page] &= uint8_t(~kNewer);
    ++written;
  }
  readback_buffer_->unmap();
  ++stats_.lock_write_backs;
  stats_.lock_pages += uint64_t(written + taken);
  if (vinyl_lock) {
    REXLOG_INFO("[vinyl-gpu] f={} gf={} t={} wb-end addr={:#010x}+{} locked={} written={} taken={} total={}",
                frame_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
                larecomp::vinyl_trace::NowMs(), address, size, locked, written, taken,
                written + taken);
  }
  return written + taken;
}

// ---------------------------------------------------------------------------
// reach
// ---------------------------------------------------------------------------

void ResolveMemory::SetEdram(EdramTargets* edram) {
  edram_ = edram;
  reach_ = edram && edram->aliasing();
}

void ResolveMemory::MarkInherited(const TextureKey& key, uint32_t level, int32_t x0, int32_t y0,
                                  int32_t x1, int32_t y1) {
  if (!reach_ || x1 <= x0 || y1 <= y0) {
    return;
  }
  TextureLevelStorage storage;
  cpu_timing::Scope layout_timed(cpu_timing::Section::kLayoutOther);
  const bool have_storage = LevelStorage(key, level, storage);
  layout_timed.Stop();
  if (!have_storage) {
    return;  // no storage: the encode wrote nothing there either
  }
  const uint32_t bpb_log2 = BlockLog2(storage.request.source.bytes_per_block);
  if (bpb_log2 == UINT32_MAX) {
    return;
  }
  uint32_t first_page = 0, page_span = 0;
  TouchPages(storage, bpb_log2, LevelPitch(storage.request.source, bpb_log2), x0, y0, x1, y1,
             &first_page, &page_span);
  for (uint32_t i = 0; i < page_span; ++i) {
    if (touched_[i].first && first_page + i < kPageCount) {
      page_flags_[first_page + i] |= kInherited;
      ++stats_.inherited_marked;
    }
  }
  // Textures decoded from these pages bind again, through Bind's check.
  TouchDecoded(storage.address, uint32_t(std::min<uint64_t>(storage.extent, UINT32_MAX)), false);
}

// ---------------------------------------------------------------------------
// check (mcla_gpu_resolve_memory_check)
// ---------------------------------------------------------------------------

uint64_t ResolveMemory::CheckPoolOffset(uint32_t page) const {
  return (uint64_t(chunk_slot_[page >> (kChunkShift - kPageShift)]) << kChunkShift) |
         (uint64_t(page & (kPagesPerChunk - 1)) << kPageShift);
}

ResolveMemory::CheckPage ResolveMemory::CheckPageOf(uint32_t page) const {
  CheckPage c;
  c.page = page;
  c.flags = page_flags_[page];
  c.writer_format = page_writer_[page];
  c.writer = page_writer_key_[page];
  c.writer_frame = page_writer_frame_[page];
  return c;
}

void ResolveMemory::CheckEncodeReference(plume::RenderCommandList* list, const void* push,
                                         uint32_t push_bytes, uint32_t pipeline,
                                         uint32_t groups_x, uint32_t groups_y) {
  if (table_read_barrier_) {
    // The chunk table was written since its last read barrier: the reference reads it too.
    list->barriers(plume::RenderBarrierStage::GRAPHICS | plume::RenderBarrierStage::COMPUTE,
                   plume::RenderBufferBarrier(table_.get(), plume::RenderBufferAccess::READ));
    table_read_barrier_ = false;
  }
  // Every time, as PoolBarrier does for the real pool: encodes over the same pages keep their order.
  list->barriers(plume::RenderBarrierStage::COMPUTE,
                 plume::RenderBufferBarrier(ref_pool_.get(), plume::RenderBufferAccess::READ |
                                                                 plume::RenderBufferAccess::WRITE));
  list->setComputePipelineLayout(encode_layout_.get());
  for (uint32_t set = 0; set < 4; ++set) {
    list->setComputeDescriptorSet(heap_->texture_set(), set);
  }
  list->setComputeDescriptorSet(ref_encode_set_.get(), 4);
  list->setPipeline(encode_pipelines_[pipeline].get());
  list->setComputePushConstants(0, push, 0, push_bytes);
  list->dispatch(groups_x, groups_y, 1);
}

bool ResolveMemory::CheckGrowReference(plume::RenderCommandList* list, uint32_t chunks) {
  std::unique_ptr<plume::RenderBuffer> bigger = device_->CreateBuffer(
      plume::RenderBufferDesc::DefaultBuffer(
          uint64_t(chunks) * kChunkBytes,
          plume::RenderBufferFlag::STORAGE | plume::RenderBufferFlag::UNORDERED_ACCESS),
      "resolve memory pool (check reference)");
  if (!bigger) {
    return false;
  }
  list->barriers(plume::RenderBarrierStage::COPY,
                 plume::RenderBufferBarrier(ref_pool_.get(), plume::RenderBufferAccess::READ));
  list->barriers(plume::RenderBarrierStage::COPY,
                 plume::RenderBufferBarrier(bigger.get(), plume::RenderBufferAccess::WRITE));
  list->copyBufferRegion(plume::RenderBufferReference(bigger.get(), 0),
                         plume::RenderBufferReference(ref_pool_.get(), 0),
                         uint64_t(used_chunks_) * kChunkBytes);
  frames_->Retire(std::move(ref_pool_));
  ref_pool_ = std::move(bigger);
  return true;
}

void ResolveMemory::CheckReader(plume::RenderCommandList* list, CheckKind kind, std::string what,
                                const PageSpan* spans, size_t count) {
  if (!check_ || !ref_pool_ || !list || slot_ >= check_jobs_.size()) {
    return;
  }
  CheckJob job;
  job.kind = kind;
  job.frame = frame_;
  job.what = std::move(what);
  // The pages the reader reads that hold the console's bytes (the rest were uploaded
  // before this call, or are not valid and never read).
  for (size_t s = 0; s < count; ++s) {
    const uint32_t last = std::min(spans[s].last, kPageCount - 1);
    for (uint32_t page = spans[s].first; page <= last; ++page) {
      if ((page_flags_[page] & kValid) &&
          chunk_slot_[page >> (kChunkShift - kPageShift)] != kNoChunk) {
        job.pages.push_back(CheckPageOf(page));
      }
    }
  }
  std::sort(job.pages.begin(), job.pages.end(),
            [](const CheckPage& a, const CheckPage& b) { return a.page < b.page; });
  job.pages.erase(std::unique(job.pages.begin(), job.pages.end(),
                              [](const CheckPage& a, const CheckPage& b) { return a.page == b.page; }),
                  job.pages.end());
  if (job.pages.empty()) {
    return;
  }
  const uint64_t bytes = uint64_t(job.pages.size()) * kPageBytes;
  if (bytes > kCheckMaxBytes) {
    ++check_stats_.skipped[kind];
    return;
  }
  job.readback = device_->CreateBuffer(plume::RenderBufferDesc::ReadbackBuffer(bytes * 2),
                                       "resolve memory check readback");
  if (!job.readback) {
    ++check_stats_.skipped[kind];
    return;
  }
  // After the reader's uploads and the encodes it needed: what it reads is what is copied.
  PoolBarrier(list, PoolAccess::kCopyRead);
  list->barriers(plume::RenderBarrierStage::COPY,
                 plume::RenderBufferBarrier(ref_pool_.get(), plume::RenderBufferAccess::READ));
  const auto copy_all = [&](const plume::RenderBuffer* source, uint64_t destination) {
    size_t run_begin = 0;
    uint64_t run_pool = 0;
    uint32_t run_pages = 0;
    const auto flush = [&]() {
      if (run_pages) {
        list->copyBufferRegion(
            plume::RenderBufferReference(job.readback.get(),
                                         destination + uint64_t(run_begin) * kPageBytes),
            plume::RenderBufferReference(source, run_pool), uint64_t(run_pages) * kPageBytes);
      }
    };
    for (size_t i = 0; i < job.pages.size(); ++i) {
      const uint64_t pool = CheckPoolOffset(job.pages[i].page);
      if (run_pages && pool == run_pool + uint64_t(run_pages) * kPageBytes) {
        ++run_pages;
      } else {
        flush();
        run_begin = i;
        run_pool = pool;
        run_pages = 1;
      }
    }
    flush();
  };
  copy_all(pool_.get(), 0);
  copy_all(ref_pool_.get(), bytes);
  check_jobs_[slot_].push_back(std::move(job));
}

void ResolveMemory::CheckSweep(plume::RenderCommandList* list) {
  // Every chunk that has a place in the pool, whole; CheckReader keeps the valid pages.
  std::vector<PageSpan> spans;
  for (uint32_t chunk = 0; chunk < kChunkCount; ++chunk) {
    if (chunk_slot_[chunk] != kNoChunk) {
      spans.push_back(PageSpan{chunk * kPagesPerChunk, chunk * kPagesPerChunk + kPagesPerChunk - 1});
    }
  }
  CheckReader(list, kCheckSweep, "the whole pool", spans.data(), spans.size());
}

void ResolveMemory::CheckVerify(std::vector<CheckJob>& jobs) {
  for (CheckJob& job : jobs) {
    const auto* mapped = job.readback ? static_cast<const uint8_t*>(job.readback->map()) : nullptr;
    if (!mapped) {
      ++check_stats_.unverified;
      continue;
    }
    const uint64_t bytes = uint64_t(job.pages.size()) * kPageBytes;
    CheckCompare(job.kind, job.what, job.frame, job.pages, mapped, mapped + bytes);
    job.readback->unmap();
  }
  jobs.clear();
}

void ResolveMemory::CheckCompare(CheckKind kind, const std::string& what, uint64_t frame,
                                 const std::vector<CheckPage>& pages, const uint8_t* pool,
                                 const uint8_t* reference) {
  CheckStats& s = check_stats_;
  ++s.readers[kind];
  s.pages[kind] += pages.size();
  s.bytes[kind] += uint64_t(pages.size()) * kPageBytes;
  uint64_t bad_pages = 0;
  for (size_t i = 0; i < pages.size(); ++i) {
    const uint8_t* a = pool + i * kPageBytes;
    const uint8_t* b = reference + i * kPageBytes;
    if (std::memcmp(a, b, kPageBytes) == 0) {
      continue;
    }
    ++bad_pages;
    uint32_t differing = 0;
    uint32_t first = UINT32_MAX;
    uint32_t first_pool = 0, first_reference = 0;
    for (uint32_t d = 0; d < kPageBytes / 4; ++d) {
      uint32_t x = 0, y = 0;
      std::memcpy(&x, a + size_t(d) * 4, 4);
      std::memcpy(&y, b + size_t(d) * 4, 4);
      if (x != y) {
        if (first == UINT32_MAX) {
          first = d;
          first_pool = x;
          first_reference = y;
        }
        ++differing;
      }
    }
    s.bad_dwords += differing;
    if (check_logged_ >= 16) {
      continue;
    }
    ++check_logged_;
    const CheckPage& cp = pages[i];
    std::string writer = "guest memory (uploaded, or no encode since the CPU wrote it)";
    if ((cp.flags & kNewer) && cp.writer_format != 0xFF && cp.writer < writer_keys_.size()) {
      writer = std::format("an encode into {}, {} frame(s) before the read",
                           writer_keys_[cp.writer].Describe(), uint32_t(frame) - cp.writer_frame);
    }
    // The waiting encodes that covered the page (dropped, or recorded and when), newest first.
    std::vector<const CheckEvent*> hits;
    for (const CheckEvent& e : check_events_) {
      if (e.first_page <= cp.page && cp.page <= e.last_page) {
        hits.push_back(&e);
      }
    }
    std::sort(hits.begin(), hits.end(),
              [](const CheckEvent* x, const CheckEvent* y) { return x->now > y->now; });
    std::string events;
    for (size_t h = 0; h < hits.size() && h < 3; ++h) {
      const CheckEvent& e = *hits[h];
      events += std::format(
          "{}{} at frame {} (made at frame {}): {} level {} ({}, {})-({}, {}), pages {:#x}-{:#x}",
          events.empty() ? "; encodes over the page: " : "; ",
          e.dropped ? std::string("dropped by a later resolve")
                    : std::format("recorded for {}", kReasonNames[e.reason]),
          e.now, e.made, e.key.Describe(), e.level, e.x0, e.y0, e.x1, e.y1, e.first_page,
          e.last_page);
    }
    REXLOG_ERROR(
        "[gpu] resolve memory check: DIFFERENT {} of 16 logged: {} reader '{}' (frame {}): page "
        "{:#010x} (valid {}, newer {}) last written by {}; {} of {} dwords differ, the first at "
        "+{:#x}: pool {:#010x}, reference {:#010x}{}",
        check_logged_, kCheckNames[kind], what, frame, cp.page << kPageShift,
        (cp.flags & kValid) ? "yes" : "no", (cp.flags & kNewer) ? "yes" : "no", writer, differing,
        kPageBytes / 4, first * 4, first_pool, first_reference, events);
  }
  if (bad_pages) {
    ++s.bad_readers[kind];
    s.bad_pages[kind] += bad_pages;
  }
}

void ResolveMemory::CheckPushEvent(const CheckEvent& event) {
  if (check_events_.size() < kCheckEvents) {
    check_events_.push_back(event);
  } else {
    check_events_[check_events_next_ % kCheckEvents] = event;
  }
  ++check_events_next_;
}

void ResolveMemory::CheckNoteDropped(const Pending& p) {
  ++check_stats_.dropped;
  CheckEvent e;
  e.dropped = true;
  e.key = p.key;
  e.level = p.level;
  e.x0 = p.x0;
  e.y0 = p.y0;
  e.x1 = p.x1;
  e.y1 = p.y1;
  e.first_page = p.first_page;
  e.last_page = p.last_page;
  e.made = p.frame;
  e.now = frame_;
  CheckPushEvent(e);
}

void ResolveMemory::CheckNoteRecorded(const Pending& p, FlushReason reason) {
  ++check_stats_.recorded;
  // The invariant a delay rests on: the product still holds the texels of this encode, so no
  // resolve wrote this level over its rectangle after it (BeforeResolve drops or sends it first).
  const auto first_later = std::upper_bound(
      check_writes_.begin(), check_writes_.end(), p.check_serial,
      [](uint64_t serial, const CheckWrite& w) { return serial < w.serial; });
  for (auto it = first_later; it != check_writes_.end(); ++it) {
    const CheckWrite& w = *it;
    if (w.level == p.level && w.x0 < p.x1 && p.x0 < w.x1 && w.y0 < p.y1 && p.y0 < w.y1 &&
        w.key == p.key) {
      ++check_stats_.rewritten;
      if (check_rewrites_logged_ < 16) {
        ++check_rewrites_logged_;
        REXLOG_ERROR(
            "[gpu] resolve memory check: REWRITTEN {} of 16 logged: the encode of {} level {} "
            "({}, {})-({}, {}) made at frame {} is recorded at frame {} for {}, after a resolve "
            "wrote ({}, {})-({}, {}) of the same level at frame {}: the product no longer holds "
            "its texels",
            check_rewrites_logged_, p.key.Describe(), p.level, p.x0, p.y0, p.x1, p.y1, p.frame,
            frame_, kReasonNames[size_t(reason)], w.x0, w.y0, w.x1, w.y1, w.frame);
      }
      break;
    }
  }
  CheckEvent e;
  e.dropped = false;
  e.reason = uint32_t(reason);
  e.key = p.key;
  e.level = p.level;
  e.x0 = p.x0;
  e.y0 = p.y0;
  e.x1 = p.x1;
  e.y1 = p.y1;
  e.first_page = p.first_page;
  e.last_page = p.last_page;
  e.made = p.frame;
  e.now = frame_;
  CheckPushEvent(e);
}

void ResolveMemory::CheckTrimWrites() {
  // The ledger keeps the writes that a waiting encode may still have to be compared with.
  const uint64_t oldest = pending_.empty() ? check_serial_ : pending_.front().check_serial;
  size_t n = 0;
  while (n < check_writes_.size() && check_writes_[n].serial <= oldest) {
    ++n;
  }
  check_writes_.erase(check_writes_.begin(), check_writes_.begin() + std::ptrdiff_t(n));
}

void ResolveMemory::CheckLog(const char* when) {
  const CheckStats& s = check_stats_;
  uint64_t readers = 0, bytes = 0, bad_readers = 0, bad_pages = 0, skipped = 0;
  std::string kinds;
  for (size_t k = 0; k < size_t(kCheckKinds); ++k) {
    readers += s.readers[k];
    bytes += s.bytes[k];
    bad_readers += s.bad_readers[k];
    bad_pages += s.bad_pages[k];
    skipped += s.skipped[k];
    kinds += std::format("{}{} {} ({} different)", kinds.empty() ? "" : ", ", kCheckNames[k],
                         s.readers[k], s.bad_readers[k]);
  }
  const std::string text = std::format(
      "resolve memory check: {} at frame {}, encode delay {}: readers compared {} [{}], bytes "
      "compared {}, readers with a different page {} ({} pages, {} dwords), readers not compared "
      "{} (too big or no buffer) + {} (not read), waiting encodes recorded {} of which the "
      "product had been rewritten {}, waiting encodes dropped {}",
      when, frame_, delay_, readers, kinds, bytes, bad_readers, bad_pages, s.bad_dwords, skipped,
      s.unverified, s.recorded, s.rewritten, s.dropped);
  if (bad_readers != 0 || s.rewritten != 0) {
    REXLOG_ERROR("[gpu] {}", text);
  } else {
    REXLOG_INFO("[gpu] {}", text);
  }
}

void ResolveMemory::CheckFinish() {
  if (!check_) {
    return;
  }
  check_ = false;
  // The GPU is idle: the copies of the last frames can be read. The frame being recorded when the
  // renderer stopped may be a list that was abandoned: its jobs are not read.
  if (device_ && !device_->IsLost()) {
    for (std::vector<CheckJob>& jobs : check_jobs_) {
      size_t kept = 0;
      for (size_t i = 0; i < jobs.size(); ++i) {
        if (jobs[i].frame == frame_) {
          ++check_stats_.unverified;
          continue;
        }
        if (kept != i) {
          jobs[kept] = std::move(jobs[i]);
        }
        ++kept;
      }
      jobs.erase(jobs.begin() + std::ptrdiff_t(kept), jobs.end());
      CheckVerify(jobs);
    }
  }
  CheckLog("final");
  const CheckStats& s = check_stats_;
  uint64_t bad = 0;
  std::string missing;
  for (size_t k = 0; k < size_t(kCheckKinds); ++k) {
    bad += s.bad_readers[k];
    if (s.readers[k] == 0) {
      missing += std::format("{}{}", missing.empty() ? "" : ", ", kCheckNames[k]);
    }
  }
  const bool fail = bad != 0 || s.rewritten != 0;
  const std::string result = std::format(
      "resolve memory check: RESULT {}: {} reader(s) with a different page, {} encode(s) recorded "
      "after their product was rewritten; {} waiting encode(s) were left unrecorded at shutdown "
      "(not compared); reader kinds never exercised in this run: {}",
      fail ? "FAIL" : "PASS", bad, s.rewritten, pending_.size(),
      missing.empty() ? std::string("none") : missing);
  if (fail) {
    REXLOG_ERROR("[gpu] {}", result);
  } else {
    REXLOG_INFO("[gpu] {}", result);
  }
}

// ---------------------------------------------------------------------------
// housekeeping
// ---------------------------------------------------------------------------

void ResolveMemory::DestroyDecoded(Decoded& d, bool for_shutdown) {
  for (RegionIndex::Id& id : d.region_ids) {
    if (id == RegionIndex::kNone) {
      continue;
    }
    if (id < decoded_owners_.size()) {
      std::vector<Decoded*>& owners = decoded_owners_[id];
      owners.erase(std::remove(owners.begin(), owners.end(), &d), owners.end());
      if (owners.empty()) {
        decoded_regions_.Remove(id);
      }
    }
    id = RegionIndex::kNone;
  }
  if (for_shutdown) {
    d.views.Drop();
    return;
  }
  d.views.Release(*frames_, *heap_);
  for (auto& framebuffer : d.level_framebuffers) {
    frames_->Retire(std::move(framebuffer));
  }
  for (auto& view : d.level_views) {
    frames_->Retire(std::move(view));
  }
  frames_->Retire(std::move(d.texture));
  device_->NoteReleased(TextureBytes(d.key.width, d.key.height, d.key.levels(), d.format));
}

void ResolveMemory::EvictSome() {
  bool any = false;
  for (auto it = decoded_.begin(); it != decoded_.end();) {
    Decoded& d = *it->second;
    if (d.last_frame + kEvictFrames < frame_) {
      DestroyDecoded(d, false);
      ++stats_.evicted;
      any = true;
      it = decoded_.erase(it);
    } else {
      ++it;
    }
  }
  if (any) {
    textures_->BumpEpoch();  // no memoized binding may name a released slot
  }
}

TrimResult ResolveMemory::Trim(uint64_t idle_frames, uint64_t bytes, uint32_t max_items) {
  TrimResult result;
  std::vector<Decoded*> idle;
  for (const auto& [key, decoded] : decoded_) {
    if (decoded->last_frame + idle_frames < frame_) {
      idle.push_back(decoded.get());
    }
  }
  std::sort(idle.begin(), idle.end(),
            [](const Decoded* a, const Decoded* b) { return a->last_frame < b->last_frame; });
  for (Decoded* d : idle) {
    if (result.bytes >= bytes || result.items >= max_items) {
      break;
    }
    result.bytes += TextureBytes(d->key.width, d->key.height, d->key.levels(), d->format);
    ++result.items;
    const TextureKey key = d->key;
    DestroyDecoded(*d, false);
    ++stats_.evicted;
    decoded_.erase(key);
  }
  if (result.items) {
    textures_->BumpEpoch();  // no memoized binding may name a released slot
  }
  return result;
}

uint64_t ResolveMemory::HeldBytes() const {
  uint64_t bytes = uint64_t(pool_chunks_) * kChunkBytes;
  for (const auto& [key, decoded] : decoded_) {
    bytes += TextureBytes(decoded->key.width, decoded->key.height, decoded->key.levels(),
                          decoded->format);
  }
  return bytes;
}

std::string ResolveMemory::TakeSummary(uint64_t frames) {
  const double f = frames ? double(frames) : 1.0;
  std::string text = std::format(
      "resolve memory: encodes {:.1f}/frame ({:.2f} MiB/frame), {} failed, {} replaced before "
      "running | batches {:.2f}/frame, {} barriers inside them | pool {} of {} chunks ({:.1f} of "
      "{} MiB), grown {}, chunks placed {}, pages uploaded {} | fetches over it {} checked, {} "
      "bound, {} decoded ({} levels), {} unsupported, {} failed | decoded textures {} live, {} "
      "evicted | CPU writes into its pages {} ({} with bytes guest memory lacked) | locks "
      "written back {} ({} pages, {} not held whole)",
      double(stats_.encodes) / f, double(stats_.encoded_bytes) / f / 1048576.0,
      stats_.encode_failures, stats_.encodes_dropped, double(stats_.flushes) / f, stats_.waves,
      used_chunks_, pool_chunks_,
      double(uint64_t(used_chunks_) * kChunkBytes) / 1048576.0,
      uint64_t(pool_chunks_) * kChunkBytes >> 20, stats_.pool_growths, stats_.chunks_placed,
      stats_.pages_uploaded, stats_.holds_checks, stats_.binds, stats_.decodes,
      stats_.decoded_levels, stats_.bind_unsupported, stats_.bind_failures, decoded_.size(),
      stats_.evicted, stats_.cpu_writes, stats_.cpu_writes_newer, stats_.lock_write_backs,
      stats_.lock_pages, stats_.lock_pages_unknown);
  if (stats_.lock_pages_ahead || stats_.lock_pages_ahead_used) {
    text += std::format(
        " | locks read ahead: {} pages kept, {} taken by their lock, {} locks without a wait",
        stats_.lock_pages_ahead, stats_.lock_pages_ahead_used, stats_.locks_without_wait);
  }
  if (stats_.vertex_copies) {
    text += std::format(" | vertex streams built from it {:.1f}/frame ({:.2f} MiB/frame), {} failed",
                        double(stats_.vertex_copies) / f,
                        double(stats_.vertex_copy_bytes) / f / 1048576.0,
                        stats_.vertex_copy_failures);
  }
  // Batches by reason: encodes recorded, and the ones the reason
  // needed -- for the end of the frame, the ones a resolve of the next frame
  // wrote again whole.
  std::string reasons;
  for (size_t r = 0; r < size_t(FlushReason::kCount); ++r) {
    if (!stats_.batches_by[r]) {
      continue;
    }
    reasons += std::format("{}{} {:.2f}/frame ({:.1f} encodes", reasons.empty() ? "" : ", ",
                           kReasonNames[r], double(stats_.batches_by[r]) / f,
                           double(stats_.recorded_by[r]) / f);
    if (r == size_t(FlushReason::kEndOfFrame)) {
      reasons += std::format(", {:.1f} written again whole in the next frame)",
                             double(stats_.rewritten_next_frame) / f);
    } else if (r == size_t(FlushReason::kRemake)) {
      reasons += ")";
    } else {
      reasons += std::format(", {:.1f} needed)", double(stats_.needed_by[r]) / f);
    }
  }
  text += std::format(" | batches by reason: {} | pages uploaded under a waiting encode {}",
                      reasons.empty() ? std::string("none") : reasons,
                      stats_.uploads_under_waiting);
  if (delay_ > 0 || stats_.waiting_max > 0) {
    text += std::format(" | encode delay {}: {:.1f} waiting after each frame (max {})", delay_,
                        double(stats_.waiting_sum) / f, stats_.waiting_max);
  }
  if (stats_.depth_product_encodes) {
    text += std::format(
        " | depth copies encoded from their product {:.1f}/frame, {:.1f} replaced before running",
        double(stats_.depth_product_encodes) / f, double(stats_.depth_product_dropped) / f);
  }
  if (stats_.fused_encodes) {
    text += std::format(" | depth copies written by their resolve pass {:.1f}/frame",
                        double(stats_.fused_encodes) / f);
  }
  if (reach_) {
    text += std::format(" | reach: {} pages marked by inherited resolves", stats_.inherited_marked);
  }
  stats_ = Stats{};
  return text;
}

}  // namespace mcla::gpu
