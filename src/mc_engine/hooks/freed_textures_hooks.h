#pragma once
// What the texture destructor hook (src/native_gfx/hooks.cpp) tells freed_textures.cpp.

#include <cstdint>

namespace mc::freed_textures {

// Before grcTextureXenon's destructor.
void TextureDestroying(uint8_t* base, uint32_t texture);

}  // namespace mc::freed_textures
