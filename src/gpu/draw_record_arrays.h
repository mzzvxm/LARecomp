#pragma once

#include "draw_be_words.h"
#include "records.h"

#include <cstring>

namespace mcla::gpu {

inline void CopyDrawSamplerAndStrides(DrawRecord& record, const uint8_t* samplers,
                                      const uint8_t* strides) {
  CopyDrawBeWords(record.sampler_textures, samplers, guest::kSamplerCount);
  std::memcpy(record.stream_strides, strides, sizeof(record.stream_strides));
}

}  // namespace mcla::gpu
