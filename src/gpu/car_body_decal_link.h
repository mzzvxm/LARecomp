#pragma once

#include <atomic>
#include <cstdint>

namespace mcla::gpu::car_body_shadow {

// Bracket only the guest quad draw. The capture copies the key into that draw's
// packet so the renderer sees the same object, even across threads and frames.
inline std::atomic<bool> capture_decal_keys{false};
inline thread_local uint32_t guest_decal_key = 0;
inline constexpr uint64_t kDecalVs = 0xA829AE1437B66C8Bull;
inline constexpr uint64_t kDecalPs = 0x0252424701F07592ull;

}  // namespace mcla::gpu::car_body_shadow
