#pragma once
// Pictures of player-made decals: a file on disk -> 512 x 512 BC3 -> the bytes the
// game's shape texture and the editor's icon hold. No SDK, no game.

#include <cstdint>
#include <string>
#include <vector>

namespace larecomp::decals {

// Any picture stb reads or a .dds, centred in the square with a clear margin and its
// proportions kept. False with `error` set when it is not a usable picture.
bool PictureFromFile(const std::vector<uint8_t>& file, std::vector<uint8_t>& picture,
                     std::string& error);

// The picture shown while the decals folder is empty.
std::vector<uint8_t> PlaceholderPicture();

// kPictureBytes in, kTexBytes out: the shape with its smaller levels, then the icon.
bool BuildTex(const std::vector<uint8_t>& picture, std::vector<uint8_t>& tex);

// The picture as a .dds file; PictureFromFile gives back the same bytes.
std::vector<uint8_t> PictureToDds(const std::vector<uint8_t>& picture);

// Tightly packed RGBA8 of `width` x `height` BC3 blocks.
void DecodeBc3(const uint8_t* blocks, uint32_t width, uint32_t height, std::vector<uint8_t>& rgba);

// What the picture shows, without the clear part around it and no larger than `max_w` x
// `max_h`, for a window to draw. RGBA8; false when there is nothing to see.
struct Preview {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
};
bool MakePreview(const std::vector<uint8_t>& picture, uint32_t max_w, uint32_t max_h, Preview& out);

// Width and height of a picture file, without decoding it where its kind allows.
bool PictureSize(const std::vector<uint8_t>& file, uint32_t& width, uint32_t& height);

}  // namespace larecomp::decals
