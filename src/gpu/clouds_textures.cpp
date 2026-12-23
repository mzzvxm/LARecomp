#include "clouds_textures.h"
#include "clouds_textures_data.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <rex/platform/file.h>
#include <rex/logging/log_category.h>

#include "citypack/city_zstd.h"
#include "device.h"
#include "frame.h"
#include "upload.h"

namespace mcla::gpu {
namespace {

constexpr const char* kPrefix = "[clouds]";
constexpr plume::RenderBarrierStages kReadStages =
    plume::RenderBarrierStage::GRAPHICS | plume::RenderBarrierStage::COMPUTE;

struct TexSpec {
  const char* name;
  const char* override_file;
  uint32_t width;
  uint32_t height;
  uint32_t bpp;  // 1 (R8_UNORM) or 4 (R8G8B8A8_UNORM)
  size_t data_offset;
  size_t data_size;
  bool is_volume_64;
};

constexpr TexSpec kSpecs[6] = {
    {"clouds_noise_2d", "noise.dds", 512, 512, 4, clouds_data::kNoiseOffset, clouds_data::kNoiseSize, false},
    {"clouds_curl_2d", "curlnoise.dds", 32, 1024, 4, clouds_data::kCurlOffset, clouds_data::kCurlSize, false},
    {"clouds_types_2d", "cloudtypes.dds", 128, 128, 4, clouds_data::kCloudTypesOffset, clouds_data::kCloudTypesSize, false},
    {"clouds_worley_bubbly_atlas", "worley_bubbly_volume.dds", 512, 512, 1, clouds_data::kWorleyBubblyOffset, clouds_data::kWorleyBubblySize, true},
    {"clouds_worley_swirley_atlas", "worley_swirley_volume.dds", 512, 512, 1, clouds_data::kWorleySwirleyOffset, clouds_data::kWorleySwirleySize, true},
    {"clouds_worley_noise_atlas", "worley_noise_volume.dds", 512, 512, 4, clouds_data::kWorleyNoiseOffset, clouds_data::kWorleyNoiseSize, true},
};

uint32_t AlignUp(uint32_t value, uint32_t align) {
  return (value + align - 1u) & ~(align - 1u);
}

// Optional disk override loader from <exe>/assets/clouds/<name>.dds for live tuning.
bool TryLoadDdsOverride(const std::filesystem::path& path, const TexSpec& spec, std::vector<uint8_t>* out) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return false;
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return false;
  const auto file_size = static_cast<size_t>(f.tellg());
  if (file_size < 128) return false;
  f.seekg(0);
  std::vector<uint8_t> raw(file_size);
  if (!f.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(file_size))) return false;
  if (std::memcmp(raw.data(), "DDS ", 4) != 0) return false;

  const bool is_dx10 = std::memcmp(raw.data() + 84, "DX10", 4) == 0;
  const size_t hdr = is_dx10 ? 148 : 128;
  if (file_size < hdr + spec.data_size) return false;

  uint32_t dxgi = 0;
  if (is_dx10) std::memcpy(&dxgi, raw.data() + 128, 4);
  uint32_t r_mask = 0, b_mask = 0;
  std::memcpy(&r_mask, raw.data() + 92, 4);
  std::memcpy(&b_mask, raw.data() + 100, 4);
  const bool bgra = (spec.bpp == 4) && ((is_dx10 && dxgi == 87) || (!is_dx10 && b_mask == 0xFFu && r_mask == 0xFF0000u));

  const uint8_t* src = raw.data() + hdr;
  out->resize(spec.data_size);
  if (spec.is_volume_64) {
    // Pack 64x64x64 -> 8x8 tiles of 64x64 (512x512)
    const size_t row_bytes = 64 * spec.bpp;
    const size_t atlas_row = 512 * spec.bpp;
    for (uint32_t z = 0; z < 64; ++z) {
      const size_t tx = (z & 7u) * 64u;
      const size_t ty = (z >> 3u) * 64u;
      const size_t z_off = size_t(z) * 64u * row_bytes;
      for (uint32_t y = 0; y < 64; ++y) {
        std::memcpy(out->data() + (ty + y) * atlas_row + tx * spec.bpp,
                    src + z_off + size_t(y) * row_bytes, row_bytes);
      }
    }
  } else {
    std::memcpy(out->data(), src, spec.data_size);
  }
  if (bgra) {
    for (size_t i = 0; i + 3 < out->size(); i += 4) {
      std::swap((*out)[i], (*out)[i + 2]);
    }
  }
  return true;
}

}  // namespace

CloudNoiseTextures::~CloudNoiseTextures() = default;

bool CloudNoiseTextures::EnsureUploaded(Device& device, FrameRing& frames, BindlessHeap& heap,
                                        UploadRing& upload, uint32_t frame_slot,
                                        plume::RenderCommandList* list) {
  if (slots_.Ready()) return true;
  if (failed_ || !list) return false;

  std::vector<uint8_t> raw(clouds_data::kUncompressedSize);
  std::string err;
  if (!larecomp::citypack::ZstdDecompress(clouds_data::kCompressedData, clouds_data::kCompressedSize,
                                          raw.data(), raw.size(), &err)) {
    REXLOG_ERROR("{} failed to decompress embedded noise atlases: {}", kPrefix, err);
    failed_ = true;
    return false;
  }

  const auto override_dir = rex::platform::GetExecutableFolder() / "assets" / "clouds";
  uint64_t total_bytes = 0;
  std::vector<uint8_t> override_buf;

  for (size_t i = 0; i < 6; ++i) {
    const TexSpec& spec = kSpecs[i];
    const uint8_t* pixels = raw.data() + spec.data_offset;
    if (TryLoadDdsOverride(override_dir / spec.override_file, spec, &override_buf)) {
      pixels = override_buf.data();
      REXLOG_INFO("{} loaded disk override assets/clouds/{}", kPrefix, spec.override_file);
    }

    const plume::RenderFormat fmt =
        spec.bpp == 1 ? plume::RenderFormat::R8_UNORM : plume::RenderFormat::R8G8B8A8_UNORM;
    const uint32_t row_bytes = spec.width * spec.bpp;
    const uint32_t pitch = AlignUp(row_bytes, uint32_t(kTextureCopyPitchAlignment));
    const uint32_t row_width_texels = pitch / spec.bpp;
    const uint64_t upload_bytes = uint64_t(pitch) * spec.height;

    const UploadSpan span = upload.Allocate(frame_slot, upload_bytes, kTextureCopyOffsetAlignment);
    if (!span) {
      REXLOG_WARN("{} upload ring out of space for {} ({} bytes)", kPrefix, spec.name, upload_bytes);
      return false;
    }

    auto tex = device.CreateTexture(
        plume::RenderTextureDesc::Texture2D(spec.width, spec.height, 1, fmt), spec.name);
    if (!tex) {
      REXLOG_ERROR("{} failed to create texture {}", kPrefix, spec.name);
      failed_ = true;
      return false;
    }

    for (uint32_t y = 0; y < spec.height; ++y) {
      std::memcpy(span.cpu + uint64_t(y) * pitch, pixels + uint64_t(y) * row_bytes, row_bytes);
    }

    list->barriers(plume::RenderBarrierStage::COPY,
                   plume::RenderTextureBarrier(tex.get(), plume::RenderTextureLayout::COPY_DEST));
    list->copyTextureRegion(
        plume::RenderTextureCopyLocation::Subresource(tex.get(), 0, 0),
        plume::RenderTextureCopyLocation::PlacedFootprint(span.buffer, fmt, spec.width, spec.height,
                                                          1, row_width_texels, span.offset));
    list->barriers(kReadStages,
                   plume::RenderTextureBarrier(tex.get(), plume::RenderTextureLayout::SHADER_READ));

    plume::RenderTextureViewDesc view_desc = plume::RenderTextureViewDesc::Texture2D(fmt);
    view_desc.mipLevels = 1;
    auto view = device.CreateTextureView(*tex, view_desc, spec.name);
    uint32_t slot = view ? heap.AllocateTexture(*tex, *view) : kInvalidBindlessSlot;
    if (slot == kInvalidBindlessSlot) {
      frames.Retire(std::move(view));
      frames.Retire(std::move(tex));
      REXLOG_ERROR("{} failed to bind texture {} into BindlessHeap", kPrefix, spec.name);
      failed_ = true;
      return false;
    }

    entries_[i].texture = std::move(tex);
    entries_[i].view = std::move(view);
    entries_[i].slot = slot;
    total_bytes += spec.data_size;
  }

  slots_.noise_2d = entries_[0].slot;
  slots_.curl_2d = entries_[1].slot;
  slots_.cloud_types_2d = entries_[2].slot;
  slots_.worley_bubbly = entries_[3].slot;
  slots_.worley_swirley = entries_[4].slot;
  slots_.worley_noise = entries_[5].slot;
  held_bytes_ = total_bytes;

  REXLOG_INFO("{} uploaded 6 noise textures ({} KiB, all 2D/tile-atlas bindless slots)",
              kPrefix, held_bytes_ / 1024);
  return true;
}

void CloudNoiseTextures::Shutdown(BindlessHeap* heap, FrameRing* frames) {
  for (Entry& e : entries_) {
    if (heap && e.slot != kInvalidBindlessSlot) {
      heap->ReleaseTexture(e.slot, TextureDimension::k2D);
    }
    e.slot = kInvalidBindlessSlot;
    if (frames) {
      if (e.view) frames->Retire(std::move(e.view));
      if (e.texture) frames->Retire(std::move(e.texture));
    } else {
      e.view.reset();
      e.texture.reset();
    }
  }
  slots_ = {};
  held_bytes_ = 0;
  failed_ = false;
}

}  // namespace mcla::gpu
