#pragma once
// ===========================================================================
// A picture without pixels is not copied into a texture (picture_copy_guard.cpp).
// Pure: no guest, no SDK; picture_copy_guard_test.cpp checks it.
// ===========================================================================
// grcImage::Create takes the pixels of a picture from operator new and does not look at the answer. When the game's
// memory has no room, the picture keeps a null pointer, and grcTextureXenon::Copy then reads from address 0. A crash
// report showed this while a 512x512 texture of a streamed resource was made in a full online room. The game's own code
// has no check at either place.
// A picture with a level that has no pixels is not copied. The texture is still made, with what its memory holds.
// ===========================================================================

#include <cstdint>

namespace mcla::hooks::picture_copy {

inline constexpr uint32_t kMaxLayers = 16;  // cube faces and the like hang at +28
inline constexpr uint32_t kMaxLevels = 16;  // smaller versions of a layer hang at +24
// What Copy hands the texture after the pixels: its colour scale and offset.
inline constexpr uint32_t kColourFrom[] = {48, 52, 56, 64, 68, 72};
inline constexpr uint32_t kColourTo = 40;

// `Mem` answers Read(address) (a big-endian u32) and takes Write(address, u32).
// Whether every level of every layer of the picture at `image` has pixels. No picture at all is left to the game.
template <typename Mem>
bool HasPixels(const Mem& mem, uint32_t image) {
    uint32_t layers = 0;
    for (uint32_t layer = image; layer && layers < kMaxLayers; layer = mem.Read(layer + 28), ++layers) {
        uint32_t levels = 0;
        for (uint32_t level = layer; level && levels < kMaxLevels; level = mem.Read(level + 24), ++levels)
            if (mem.Read(level + 16) == 0) return false;
    }
    return true;
}

// Everything Copy does for the texture apart from the pixels.
template <typename Mem>
void CopyColourRange(Mem& mem, uint32_t texture, uint32_t image) {
    for (uint32_t i = 0; i < 6; ++i) mem.Write(texture + kColourTo + 4 * i, mem.Read(image + kColourFrom[i]));
}

// One line for each size of picture that was missed, for the first few sizes. Not thread safe by itself.
class Sizes {
public:
    bool First(uint32_t width, uint32_t height) {
        const uint32_t size = (width << 16) | (height & 0xFFFFu);
        for (uint32_t i = 0; i < count_; ++i)
            if (seen_[i] == size) return false;
        if (count_ == kKept) return false;
        seen_[count_++] = size;
        return true;
    }

private:
    static constexpr uint32_t kKept = 8;
    uint32_t seen_[kKept] = {};
    uint32_t count_ = 0;
};

}  // namespace mcla::hooks::picture_copy
