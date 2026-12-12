#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mcla::gpu::metal_pass_hitch {

// A label can occur many times in one frame. Combine its intervals before
// picking the largest contributor, rather than picking the largest single mark.
class Passes {
 public:
  explicit Passes(size_t count) : totals_(count, 0) {}
  void Add(size_t label, uint64_t ns) { totals_[label] += ns; }
  size_t Largest() const {
    return size_t(std::max_element(totals_.begin(), totals_.end()) - totals_.begin());
  }
  uint64_t Total(size_t label) const { return totals_[label]; }

 private:
  std::vector<uint64_t> totals_;
};

}  // namespace mcla::gpu::metal_pass_hitch
