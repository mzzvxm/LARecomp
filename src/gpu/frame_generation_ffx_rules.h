#pragma once

#include <cstdint>

namespace mcla::gpu::ffx_fg {

template <class Header>
constexpr void LinkDescriptors(Header& create, Header& version, Header& backend, Header& override_id) {
  create.pNext = &version;
  version.pNext = &backend;
  backend.pNext = &override_id;
  override_id.pNext = nullptr;
}

constexpr int64_t RealPresentDeadline(bool generated_presented, int64_t shown_at, int64_t delay,
                                      int64_t now) {
  return generated_presented && shown_at != 0 ? shown_at + delay : now;
}

}  // namespace mcla::gpu::ffx_fg
