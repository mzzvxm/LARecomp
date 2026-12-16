#pragma once

#include <array>
#include <cstdint>
#include <cstring>

#include "shaderpack/variant_chain.h"

namespace mcla::gpu {

// CPU snapshots of the last four successful packed uploads. The span belongs to
// the frame slot and is never read back to compare constants.
template <typename Shared, typename Span>
class VariantConstantsUpload {
 public:
  enum class Result { kReused, kUploaded, kFailed };

  void ForgetSpans() {
    for (Entry& entry : entries_) {
      entry.span = {};
    }
  }

  template <typename Fill, typename Allocate>
  Result Upload(uint32_t features, const larecomp::shaderpack::chain::ConstantsLayout& layout,
                const Shared& shared, Span& out, Fill fill, Allocate allocate) {
    if (layout.count == 0) {
      return Result::kReused;
    }

    // Each fill writes its entire window, even on a hit. Fill any gaps with the
    // same zeros as the old scratch entry and leave the unused capacity alone.
    Tail tail;
    uint32_t end = sizeof(Shared);
    for (uint32_t i = 0; i < layout.count; ++i) {
      const auto& window = layout.windows[i];
      if (window.offset > end) {
        std::memset(tail.data() + (end - sizeof(Shared)), 0, window.offset - end);
      }
      fill(window, tail.data() + (window.offset - sizeof(Shared)));
      end = window.offset + window.bytes;
    }
    if (layout.total_bytes > end) {
      std::memset(tail.data() + (end - sizeof(Shared)), 0, layout.total_bytes - end);
    }

    const uint32_t tail_bytes = layout.total_bytes - uint32_t(sizeof(Shared));
    for (const Entry& entry : entries_) {
      // The feature bits uniquely select the layout and thus the tail length.
      if (entry.span && entry.features == features &&
          std::memcmp(&entry.shared, &shared, sizeof(shared)) == 0 &&
          std::memcmp(entry.tail.data(), tail.data(), tail_bytes) == 0) {
        out = entry.span;
        return Result::kReused;
      }
    }

    const Span span = allocate(layout.total_bytes);
    if (!span) {
      return Result::kFailed;
    }
    std::memcpy(span.cpu, &shared, sizeof(shared));
    std::memcpy(span.cpu + sizeof(shared), tail.data(), tail_bytes);

    Entry& entry = entries_[next_++ % entries_.size()];
    entry.features = features;
    entry.shared = shared;
    std::memcpy(entry.tail.data(), tail.data(), tail_bytes);
    entry.span = span;
    out = span;
    return Result::kUploaded;
  }

 private:
  static_assert(sizeof(Shared) == larecomp::shaderpack::chain::kSharedConstantsBytes);
  using Tail = std::array<uint8_t, larecomp::shaderpack::chain::MaxConstantsBytes() - sizeof(Shared)>;

  struct Entry {
    uint32_t features = 0;
    Shared shared{};
    Tail tail{};
    Span span{};
  };
  std::array<Entry, 4> entries_{};
  uint32_t next_ = 0;
};

}  // namespace mcla::gpu
