#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mcla::gpu::metal_pass_hitch {

// Keep all slow frames and periodic normal frames for comparisons on a repeated route.
inline bool RecordPassDetail(uint64_t frame_ns, uint64_t frame) {
  return frame_ns > 45'000'000 || frame % 10 == 0;
}

// A label can occur many times in one frame. Combine its intervals before
// picking the largest contributor, rather than picking the largest single mark.
class Passes {
 public:
  explicit Passes(size_t count) : totals_(count, 0) {}
  void Add(size_t label, uint64_t ns) { totals_[label] += ns; }
  size_t Largest() const {
    return size_t(std::max_element(totals_.begin(), totals_.end()) - totals_.begin());
  }
  std::vector<size_t> Top(size_t limit) const {
    std::vector<size_t> labels;
    for (size_t i = 0; i < totals_.size(); ++i) {
      if (totals_[i]) labels.push_back(i);
    }
    std::sort(labels.begin(), labels.end(), [&](size_t a, size_t b) {
      return totals_[a] > totals_[b] || (totals_[a] == totals_[b] && a < b);
    });
    if (labels.size() > limit) labels.resize(limit);
    return labels;
  }
  uint64_t Total(size_t label) const { return totals_[label]; }

 private:
  std::vector<uint64_t> totals_;
};

}  // namespace mcla::gpu::metal_pass_hitch
