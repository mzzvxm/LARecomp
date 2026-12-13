#pragma once

namespace mcla::gpu::ao_visibility {

// Assumed thickness of occluders for visibility, in metres along the view ray.
// Bounce light has its own per-strength thickness.
inline constexpr float kThickness = 1.0f;

}  // namespace mcla::gpu::ao_visibility
