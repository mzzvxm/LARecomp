#pragma once

#include <string_view>

namespace larecomp::shaderpack {

// Compose stages into the same shader without redefining the common helpers.
// Changes to these functions require a version bump for each variant that
// embeds or uses them.
#define MCLA_BINDLESS_STRINGIFY(...) #__VA_ARGS__
#define MCLA_BINDLESS_COMMON_CODE(...) MCLA_BINDLESS_STRINGIFY(__VA_ARGS__)
inline constexpr std::string_view kBindlessIndexHlsl =
    "#ifndef MCLA_SHADERPACK_BINDLESS_SLOTS\n"
    "#define MCLA_SHADERPACK_BINDLESS_SLOTS\n"
#include "gpu/hlsl/bindless_slots.hlsli"
    "\n#endif\n";
#undef MCLA_BINDLESS_STRINGIFY

}  // namespace larecomp::shaderpack
