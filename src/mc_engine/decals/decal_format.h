#pragma once
// Player-made decals: the numbers and byte layouts everything else agrees on.
// No SDK, no game, no files.
//
// The game's vinyl layers name a shape as group * 1000 + index. Group 9 ("stock")
// has 21 shapes the editor never shows, so the rest of that group is ours:
//   98         always clear: a decal of a car that arrived and cannot be shown
//   99         the picture shown while the decals folder is empty
//   100..599   the player's own decals; an index belongs to one picture for good,
//              because saves store the shape number as it is
//   600..999   other players' decals, given out while they are around
//
// A car sent to other players carries "wire" shape numbers instead, 23000 and up:
// a build that does not know them drops the layer. A wire number is made from the
// picture's hash, and the sheet of the car (its fingerprint) says which picture each
// one is.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../../settings_ui/sha256.h"

namespace larecomp::decals {

inline constexpr uint32_t kGroup = 9;
inline constexpr uint32_t kGroupSize = 1000;
inline constexpr uint32_t kBlankIndex = 98;
inline constexpr uint32_t kPlaceholder = 99;
inline constexpr uint32_t kLibraryFirst = 100;
inline constexpr uint32_t kLibraryCount = 500;
inline constexpr uint32_t kOnlineFirst = 600;
inline constexpr uint32_t kOnlineCount = 400;
inline constexpr uint32_t kShapeBase = kGroup * 1000;

inline constexpr uint32_t kWireFirst = 23000;
inline constexpr uint32_t kWireCount = 32768 - kWireFirst;

// Different pictures one car may bring along.
inline constexpr size_t kMaxPerCar = 12;

inline constexpr bool IsLibraryIndex(uint32_t index) {
    return index >= kLibraryFirst && index < kLibraryFirst + kLibraryCount;
}
inline constexpr bool IsOnlineIndex(uint32_t index) {
    return index >= kOnlineFirst && index < kOnlineFirst + kOnlineCount;
}
inline constexpr bool IsOurShape(uint32_t shape) {
    return shape >= kShapeBase + kPlaceholder && shape < kShapeBase + kGroupSize;
}
inline constexpr bool IsWireShape(uint32_t shape) {
    return shape >= kWireFirst && shape < kWireFirst + kWireCount;
}

// ---------------------------------------------------------------- hashes

using Hash = std::array<uint8_t, 32>;
using Fingerprint = std::array<uint8_t, 16>;

template <size_t N>
std::string ToHex(const std::array<uint8_t, N>& bytes) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(N * 2);
    for (uint8_t b : bytes) {
        out.push_back(kDigits[b >> 4]);
        out.push_back(kDigits[b & 15]);
    }
    return out;
}

template <size_t N>
bool FromHex(std::string_view text, std::array<uint8_t, N>& out) {
    if (text.size() != N * 2) return false;
    for (size_t i = 0; i < N * 2; ++i) {
        const char c = text[i];
        uint8_t v;
        if (c >= '0' && c <= '9') v = uint8_t(c - '0');
        else if (c >= 'a' && c <= 'f') v = uint8_t(c - 'a' + 10);
        else return false;
        out[i / 2] = uint8_t(i % 2 ? (out[i / 2] | v) : (v << 4));
    }
    return true;
}

inline Hash HashBytes(const void* data, size_t size) {
    Hash out{};
    FromHex(settings_ui::Sha256(std::string_view(static_cast<const char*>(data), size)), out);
    return out;
}

inline uint32_t FirstWireOf(const Hash& hash) {
    const uint32_t v = (uint32_t(hash[0]) << 24) | (uint32_t(hash[1]) << 16) |
                       (uint32_t(hash[2]) << 8) | uint32_t(hash[3]);
    return kWireFirst + v % kWireCount;
}

// ---------------------------------------------------------------- pictures

// A picture is 512 x 512 BC3, base level only: the levels below are made by whoever
// shows it, so there is nothing in it to parse.
inline constexpr uint32_t kSide = 512;
inline constexpr size_t kBlock = 16;
inline constexpr size_t kPictureBlocks = size_t(kSide / 4) * (kSide / 4);
inline constexpr size_t kPictureBytes = kPictureBlocks * kBlock;

// What the game's own shape files hold: the base level, then the tiled levels below.
inline constexpr size_t kShapeBytes = 384 * 1024;
inline constexpr size_t kShapeLevels = 8;  // 512 .. 4
// The editor's icon, 64 x 64 inside a 128-wide tiled surface.
inline constexpr uint32_t kIconSide = 64;
inline constexpr size_t kIconBytes = 16 * 1024;
inline constexpr size_t kTexBytes = kShapeBytes + kIconBytes;

// Block runs: 0..127 = that many + 1 blocks follow, 128..255 = one block follows,
// repeated (n - 127) times.
inline constexpr size_t MaxPackedBytes(size_t bytes) {
    return bytes + (bytes / kBlock + 127) / 128;
}

inline std::vector<uint8_t> PackBlocks(const uint8_t* data, size_t bytes) {
    std::vector<uint8_t> out;
    const size_t blocks = bytes / kBlock;
    const auto same = [&](size_t a, size_t b) {
        return std::memcmp(data + a * kBlock, data + b * kBlock, kBlock) == 0;
    };
    size_t i = 0;
    while (i < blocks) {
        size_t run = 1;
        while (i + run < blocks && run < 128 && same(i, i + run)) ++run;
        if (run >= 2) {
            out.push_back(uint8_t(127 + run));
            out.insert(out.end(), data + i * kBlock, data + (i + 1) * kBlock);
            i += run;
            continue;
        }
        size_t end = i + 1;
        while (end < blocks && end - i < 128 && !(end + 1 < blocks && same(end, end + 1))) ++end;
        out.push_back(uint8_t(end - i - 1));
        out.insert(out.end(), data + i * kBlock, data + end * kBlock);
        i = end;
    }
    return out;
}

// Exactly `bytes` or nothing.
inline bool UnpackBlocks(const uint8_t* in, size_t size, size_t bytes, std::vector<uint8_t>& out) {
    out.clear();
    if (size > MaxPackedBytes(bytes)) return false;
    out.reserve(bytes);
    size_t at = 0;
    while (at < size) {
        const uint8_t op = in[at++];
        if (op < 128) {
            const size_t n = (size_t(op) + 1) * kBlock;
            if (n > size - at || n > bytes - out.size()) return false;
            out.insert(out.end(), in + at, in + at + n);
            at += n;
        } else {
            const size_t times = size_t(op) - 127;
            if (kBlock > size - at || times * kBlock > bytes - out.size()) return false;
            for (size_t k = 0; k < times; ++k) out.insert(out.end(), in + at, in + at + kBlock);
            at += kBlock;
        }
    }
    return out.size() == bytes;
}

// ---------------------------------------------------------------- tiling

// Where block (x, y) sits in an Xbox 360 tiled surface of 16-byte blocks.
inline constexpr uint32_t TiledBlock(uint32_t x, uint32_t y, uint32_t pitch_blocks) {
    const uint32_t aligned = (pitch_blocks + 31) & ~31u;
    constexpr uint32_t lb = 4;
    const uint32_t macro = ((x >> 5) + (y >> 5) * (aligned >> 5)) << (lb + 7);
    const uint32_t micro = ((x & 7) + ((y & 6) << 2)) << lb;
    const uint32_t off = macro + ((micro & ~15u) << 1) + (micro & 15) + ((y & 8) << (3 + lb)) + ((y & 1) << 4);
    return (((off & ~511u) << 3) + ((off & 448) << 2) + (off & 63) + ((y & 16) << 7) +
            (((((y & 8) >> 2) + (x >> 3)) & 3) << 6)) >> lb;
}

// Byte offset of block (x, y) of level `level` in a shape file's 384 KB. Levels of 16
// texels and less share one 4 KB-aligned surface, side by side.
inline constexpr size_t ShapeBlockOffset(uint32_t level, uint32_t x, uint32_t y) {
    constexpr size_t kLevelAt[kShapeLevels] = {0,        0x40000,  0x50000, 0x54000,
                                               0x58000,  0x5C000,  0x5C000, 0x5C000};
    constexpr uint32_t kTailX[kShapeLevels] = {0, 0, 0, 0, 0, 4, 2, 1};
    const uint32_t blocks = std::max(1u, (kSide >> level) / 4);
    const uint32_t pitch = level ? std::max(32u, blocks) : blocks;
    return kLevelAt[level] + size_t(TiledBlock(x + kTailX[level], y, pitch)) * kBlock;
}

// The console reads texture memory 16 bits at a time, byte-swapped.
inline void CopyBlockSwapped(const uint8_t* from, uint8_t* to) {
    for (size_t i = 0; i < kBlock; i += 2) {
        to[i] = from[i + 1];
        to[i + 1] = from[i];
    }
}

// ---------------------------------------------------------------- cars

// A vinyl layer as the game keeps it (20 bytes): scale, position, colour, skew,
// rotation (+14), shape (+16), flags. Everything but the rotation survives the trip to
// another machine bit for bit; the rotation is rounded on the way.
inline constexpr size_t kLayerBytes = 20;
struct SheetLayer {
    uint8_t surface = 0;
    std::array<uint8_t, kLayerBytes> bytes{};  // the shape already as its wire number
};

inline Fingerprint FingerprintOf(const std::vector<SheetLayer>& layers) {
    std::string text = "larecomp-decals-1";
    for (const SheetLayer& l : layers) {
        text.push_back(char(l.surface));
        text.append(reinterpret_cast<const char*>(l.bytes.data()), 14);
        text.append(reinterpret_cast<const char*>(l.bytes.data()) + 16, 4);
    }
    const Hash full = HashBytes(text.data(), text.size());
    Fingerprint out{};
    std::copy_n(full.begin(), out.size(), out.begin());
    return out;
}

struct SheetEntry {
    uint16_t wire = 0;
    Hash hash{};
    bool operator==(const SheetEntry&) const = default;
};
using Sheet = std::vector<SheetEntry>;

inline bool SheetValid(const Sheet& sheet) {
    if (sheet.empty() || sheet.size() > kMaxPerCar) return false;
    for (size_t i = 0; i < sheet.size(); ++i) {
        if (!IsWireShape(sheet[i].wire)) return false;
        for (size_t k = 0; k < i; ++k)
            if (sheet[k].wire == sheet[i].wire) return false;
    }
    return true;
}

}  // namespace larecomp::decals
