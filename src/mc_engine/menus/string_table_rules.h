// The rules of the string table bridge (string_table.cpp) that need no game: the
// layout of the two maps of the game's string manager, what a text with <D> tags
// is, and which replacements are safe to put in.
//
//   mgr = *0x8286D7FC
//   mgr+4    pointer to the loaded table {u32 buckets, u32 node** array, ...},
//            node {u32 hash, u32 entry, u32 next}; the text pointer is at
//            entry+8, a copy sized exactly to the text.
//   mgr+16   the display cache {u32 node** array, u16 buckets}, node {u32 hash,
//            u32 buffer, u32 next}. sub_82218268 looks here first and, for a key
//            the table has too, rewrites the buffer from the table's text without
//            looking at the buffer's size (sub_822180B0).
//
// A table text may build itself from others: <D>name</D> stands for the text of
// `name`, and <D>128</D> for a buffer of that size the game writes into while it
// runs. Every language load gives each text with a tag a cache buffer of its
// expanded length (sub_822184E8), measured with the lengths the parts have then.
// The same measure bounds each part when the buffer is refreshed, and it is
// taken again every time: a part that grows after the load overflows the buffer.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mc::strings::rules {

inline constexpr size_t kMaxReplacementBytes = 1023;
// What fits in the 132-byte buffer of a key the table lacks (sub_82217CA0).
inline constexpr size_t kMaxMissingKeyBytes = 131;

inline uint32_t ReadBE32(const uint8_t* base, uint32_t ea) {
    const uint8_t* p = base + ea;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

inline uint16_t ReadBE16(const uint8_t* base, uint32_t ea) {
    return uint16_t((uint16_t(base[ea]) << 8) | uint16_t(base[ea + 1]));
}

inline void WriteBE32(uint8_t* base, uint32_t ea, uint32_t value) {
    uint8_t* p = base + ea;
    p[0] = uint8_t(value >> 24);
    p[1] = uint8_t(value >> 16);
    p[2] = uint8_t(value >> 8);
    p[3] = uint8_t(value);
}

// Calls f(hash, entry) for every node of the loaded table `map`.
template <class F>
void ForEachTableEntry(const uint8_t* base, uint32_t map, F f) {
    if (!map) return;
    const uint32_t buckets = ReadBE32(base, map + 0);
    const uint32_t array = ReadBE32(base, map + 4);
    if (!buckets || buckets > (1u << 20) || !array) return;
    uint32_t total = 0;
    for (uint32_t i = 0; i < buckets; ++i) {
        uint32_t node = ReadBE32(base, array + 4 * i);
        for (int guard = 0; node && guard < 4096 && total < (1u << 20); ++guard, ++total) {
            const uint32_t next = ReadBE32(base, node + 8);
            f(ReadBE32(base, node), ReadBE32(base, node + 4));
            node = next;
        }
    }
}

// The loaded table's entry for a key, 0 when it has none.
inline uint32_t TableEntry(const uint8_t* base, uint32_t map, uint32_t hash) {
    if (!map) return 0;
    const uint32_t buckets = ReadBE32(base, map + 0);
    const uint32_t array = ReadBE32(base, map + 4);
    if (!buckets || !array) return 0;
    uint32_t node = ReadBE32(base, array + 4 * (hash % buckets));
    for (int guard = 0; node && guard < 4096; ++guard, node = ReadBE32(base, node + 8)) {
        if (ReadBE32(base, node) == hash) return ReadBE32(base, node + 4);
    }
    return 0;
}

// The display cache's buffer for a key, 0 when it has none. `mgr` is the manager.
inline uint32_t CacheValue(const uint8_t* base, uint32_t mgr, uint32_t hash) {
    if (!mgr) return 0;
    const uint32_t array = ReadBE32(base, mgr + 16);
    const uint16_t buckets = ReadBE16(base, mgr + 20);
    if (!buckets || !array) return 0;
    uint32_t node = ReadBE32(base, array + 4 * (hash % buckets));
    for (int guard = 0; node && guard < 4096; ++guard, node = ReadBE32(base, node + 8)) {
        if (ReadBE32(base, node) == hash) return ReadBE32(base, node + 4);
    }
    return 0;
}

// The hash the string table files a key under (sub_825F21E8): rage's string
// hash over the lower-cased name.
inline uint32_t KeyHash(std::string_view name) {
    uint32_t h = 0;
    for (const char ch : name) {
        uint8_t c = static_cast<uint8_t>(ch);
        if (c >= 'A' && c <= 'Z') c = uint8_t(c + 32);
        h += c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

// The names inside the <D>...</D> tags, lower-cased and sorted. False when a tag
// is not closed.
inline bool TagNames(std::string_view text, std::vector<std::string>& out) {
    out.clear();
    size_t at = 0;
    while ((at = text.find("<D>", at)) != std::string_view::npos) {
        const size_t end = text.find("</D>", at + 3);
        if (end == std::string_view::npos) return false;
        std::string name(text.substr(at + 3, end - at - 3));
        for (char& c : name)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        out.push_back(std::move(name));
        at = end + 4;
    }
    std::sort(out.begin(), out.end());
    return true;
}

// A tag that is a number: a buffer the game writes into while it runs.
inline bool HasSizeTag(std::string_view text) {
    std::vector<std::string> names;
    TagNames(text, names);
    for (const std::string& name : names) {
        if (!name.empty() && std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; }) &&
            name.find_first_not_of('0') != std::string::npos)
            return true;
    }
    return false;
}

// The conversion letters of the printf codes, in order. A '%' that does not
// start a code ("25% DAMAGE") and "%%" give nothing.
inline std::string PrintfSpecs(std::string_view text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '%') continue;
        size_t k = i + 1;
        if (k < text.size() && text[k] == '%') {
            i = k;
            continue;
        }
        while (k < text.size() && std::string_view("-+#.0123456789*hlLzjt").find(text[k]) != std::string_view::npos)
            ++k;
        if (k < text.size() && std::string_view("diuoxXfFeEgGaAcspnS").find(text[k]) != std::string_view::npos) {
            out.push_back(text[k]);
            i = k;
        }
    }
    return out;
}

inline bool ValidUtf8(std::string_view s) {
    for (size_t i = 0; i < s.size(); ++i) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        if (c < 0x80) continue;
        const size_t extra = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0;
        if (!extra || i + extra >= s.size()) return false;
        for (size_t k = 1; k <= extra; ++k)
            if ((static_cast<uint8_t>(s[i + k]) & 0xC0) != 0x80) return false;
        i += extra;
    }
    return true;
}

// The longest prefix of at most `max` bytes that does not cut a letter.
inline size_t ClampUtf8Len(std::string_view s, size_t max) {
    if (s.size() <= max) return s.size();
    size_t len = max;
    while (len > 0 && (static_cast<uint8_t>(s[len]) & 0xC0) == 0x80) --len;
    return len;
}

enum class Verdict { kOk, kSizeOriginal, kNotUtf8, kTooLong, kTags, kPrintf };

inline Verdict CheckReplacement(std::string_view original, std::string_view replacement) {
    if (HasSizeTag(original)) return Verdict::kSizeOriginal;
    if (!ValidUtf8(replacement)) return Verdict::kNotUtf8;
    if (replacement.size() > kMaxReplacementBytes) return Verdict::kTooLong;
    std::vector<std::string> have, want;
    const bool original_closed = TagNames(original, want);
    if (!TagNames(replacement, have) || !original_closed || have != want) return Verdict::kTags;
    if (PrintfSpecs(original) != PrintfSpecs(replacement)) return Verdict::kPrintf;
    return Verdict::kOk;
}

inline const char* Reason(Verdict verdict) {
    switch (verdict) {
        case Verdict::kOk: return "ok";
        case Verdict::kSizeOriginal: return "the original is a buffer the game writes into";
        case Verdict::kNotUtf8: return "not valid UTF-8";
        case Verdict::kTooLong: return "longer than 1023 bytes";
        case Verdict::kTags: return "its <D> parts differ from the original's";
        case Verdict::kPrintf: return "its % codes differ from the original's";
    }
    return "?";
}

// Whether a text may be changed from `current` to `next` bytes while the game
// runs. `built` says the text is part of another or is built from others.
// `cache_room` is what the key's cache buffer holds, or SIZE_MAX with none.
inline bool GrowthAllowedLive(bool built, size_t current, size_t next, size_t cache_room) {
    if (next > cache_room) return false;
    return !built || next <= current;
}

}  // namespace mc::strings::rules
