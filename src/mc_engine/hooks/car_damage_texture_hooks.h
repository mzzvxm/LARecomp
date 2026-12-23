#pragma once
// What the texture hooks (src/native_gfx/hooks.cpp) tell
// car_damage_texture.cpp.

#include <cstdint>

namespace mc::car_damage {

// Around grcTextureXenon's destructor, and after it is built from a resource.
void TextureDestroying(uint8_t* base, uint32_t texture);
void TextureConstructed(uint32_t texture);

}  // namespace mc::car_damage
