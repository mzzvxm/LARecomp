#include "picture_dict.h"

#include <vector>

#include "rpf3.h"
#include "xcompress.h"

namespace mc::modloader {

namespace {

constexpr std::string_view kTexturesRoot = "resources/ui/textures/";
constexpr std::string_view kPictureRoot = "garage/dyntextures/";
constexpr std::string_view kExtension = ".xtd";

constexpr uint32_t kRsc5Magic = 0x05435352u;
constexpr uint32_t kCompressedBit = 0x40000000u;
constexpr uint32_t kVirtualBase = 0x50000000u;
constexpr uint32_t kPhysicalBase = 0x60000000u;

uint32_t Load32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

std::string Lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        else if (c == '\\') c = '/';
    }
    return out;
}

// The virtual segment of a resource, read through bounds-checked offsets: the
// bytes come from a mod, so no pointer in them is trusted.
struct Segment {
    const uint8_t* data;
    size_t size;

    bool Word(size_t at, uint32_t& value) const {
        if (at > size || size - at < 4) return false;
        value = Load32(data + at);
        return true;
    }

    bool Pointer(size_t at, size_t& offset) const {
        uint32_t value = 0;
        if (!Word(at, value) || (value & 0xF0000000u) != kVirtualBase) return false;
        offset = value & 0x0FFFFFFFu;
        return offset < size;
    }

    std::string String(size_t at) const {
        std::string out;
        while (at < size && data[at] != 0 && out.size() < 255) {
            const uint8_t c = data[at++];
            out.push_back(c >= 32 && c < 127 ? static_cast<char>(c) : '?');
        }
        return out;
    }
};

}  // namespace

bool FindPictureProblem(std::string_view archive_path, const uint8_t* file, size_t size,
                        PictureProblem& out) {
    const std::string path = Lower(archive_path);
    if (!path.starts_with(std::string(kTexturesRoot) + std::string(kPictureRoot)) ||
        !path.ends_with(kExtension)) {
        return false;
    }
    if (!file || size <= 20 || Load32(file) != kRsc5Magic) return false;

    const uint32_t flag = Load32(file + 8);
    const size_t virtual_size = size_t(flag & 0x7FFu) << (((flag >> 11) & 0xFu) + 8);
    const size_t physical_size = size_t((flag >> 15) & 0x7FFu) << (((flag >> 26) & 0xFu) + 8);
    const size_t total = virtual_size + physical_size;
    if (virtual_size == 0 || total > (size_t(64) << 20)) return false;

    std::vector<uint8_t> decoded;
    Segment segment{nullptr, virtual_size};
    if (flag & kCompressedBit) {
        const size_t length = Load32(file + 16);
        if (length == 0 || length > size - 20 || !LzxDecompress(file + 20, length, decoded, total)) {
            return false;
        }
        segment.data = decoded.data();
    } else {
        if (size - 16 < total) return false;
        segment.data = file + 16;
    }

    // pgDictionary: +0x10 name hashes, +0x14 their count, +0x18 the textures.
    size_t hashes = 0;
    size_t textures = 0;
    uint32_t counts = 0;
    if (!segment.Pointer(0x10, hashes) || !segment.Word(0x14, counts) ||
        !segment.Pointer(0x18, textures)) {
        return false;
    }
    const uint32_t count = counts >> 16;
    if (count == 0 || count > 4096) return false;

    // The block map pointer of every texture first: this one stops the game.
    for (uint32_t i = 0; i < count; ++i) {
        size_t object = 0;
        uint32_t link = 0;
        if (!segment.Pointer(textures + 4 * size_t(i), object) || !segment.Word(object + 4, link)) {
            return false;
        }
        const uint32_t base = link & 0xF0000000u;
        const size_t offset = link & 0x0FFFFFFFu;
        if (link == 0 || (base == kVirtualBase && offset < virtual_size) ||
            (base == kPhysicalBase && offset < physical_size)) {
            continue;
        }
        out = PictureProblem{PictureFault::kBadTextureObject, link, {}, {}};
        return true;
    }

    std::string expected = path.substr(kTexturesRoot.size());
    expected.replace(expected.size() - kExtension.size(), kExtension.size(), ".dds");
    const uint32_t wanted = RageHash(expected);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t hash = 0;
        if (!segment.Word(hashes + 4 * size_t(i), hash)) return false;
        if (hash == wanted) return false;
    }

    size_t texture = 0;
    size_t name = 0;
    if (!segment.Pointer(textures, texture) || !segment.Pointer(texture + 0x18, name)) return false;

    out = PictureProblem{PictureFault::kWrongName, 0, std::move(expected), segment.String(name)};
    return true;
}

}  // namespace mc::modloader
