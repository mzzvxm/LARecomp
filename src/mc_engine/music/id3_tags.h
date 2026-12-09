// Artist and title out of an .mp3's ID3 tags, for the name the radio shows.
//
// ID3v2 (2.2, 2.3, 2.4) at the head of the file, with ID3v1 at the tail filling
// whatever it leaves empty. The files come from anywhere, so every size read
// from them is checked against what was actually read.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace mc::music {

// The string table copies a title into a 132-byte guest buffer.
constexpr size_t kTitleMaxBytes = 100;

// Cuts to `max` bytes without leaving half of a UTF-8 sequence behind.
inline std::string ClipUtf8(std::string text, size_t max = kTitleMaxBytes) {
    if (text.size() <= max) return text;
    size_t end = max;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
    text.resize(end);
    return text;
}

struct Id3Tags {
    std::string artist, title;  // UTF-8, empty when the file does not say
};

namespace id3 {

// Past this the rest of the tag is cover art; the text frames come before it in
// practice.
constexpr size_t kMaxTagBytes = 16u << 20;

inline void AppendUtf8(std::string& out, uint32_t c) {
    if (c < 0x80) {
        out.push_back(static_cast<char>(c));
    } else if (c < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (c >> 6)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (c >> 12)));
        out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (c >> 18)));
        out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
}

inline bool IsUtf8(const uint8_t* data, size_t size) {
    for (size_t i = 0; i < size;) {
        const uint8_t c = data[i];
        const size_t extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1
                             : (c & 0xF0) == 0xE0             ? 2
                             : (c & 0xF8) == 0xF0             ? 3
                                                              : 4;
        if (extra == 4 || extra >= size - i) return false;
        for (size_t k = 1; k <= extra; ++k) {
            if ((data[i + k] & 0xC0) != 0x80) return false;
        }
        i += extra + 1;
    }
    return true;
}

// Control characters become spaces and the ends are trimmed.
inline std::string Clean(std::string text) {
    for (char& c : text) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
    }
    const size_t first = text.find_first_not_of(' ');
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(' ') - first + 1);
}

// "Latin-1" fields often hold UTF-8, so bytes that already read as UTF-8 stay.
inline std::string FromBytes(const uint8_t* data, size_t size) {
    size_t length = 0;
    while (length < size && data[length]) ++length;
    if (IsUtf8(data, length)) {
        return Clean(std::string(reinterpret_cast<const char*>(data), length));
    }
    std::string out;
    for (size_t i = 0; i < length; ++i) AppendUtf8(out, data[i]);
    return Clean(out);
}

// A text frame: one encoding byte, then the text. Only the first of several
// NUL-separated values is taken.
inline std::string TextFrame(const uint8_t* data, size_t size) {
    if (size < 2) return {};
    const uint8_t encoding = data[0];
    ++data;
    --size;
    if (encoding == 0) return FromBytes(data, size);
    if (encoding == 3) {
        size_t length = 0;
        while (length < size && data[length]) ++length;
        if (!IsUtf8(data, length)) return {};
        return Clean(std::string(reinterpret_cast<const char*>(data), length));
    }
    if (encoding != 1 && encoding != 2) return {};

    bool big = encoding == 2;
    size_t at = 0;
    if (size >= 2 && ((data[0] == 0xFF && data[1] == 0xFE) || (data[0] == 0xFE && data[1] == 0xFF))) {
        big = data[0] == 0xFE;
        at = 2;
    }
    const auto unit = [&](size_t i) -> uint32_t {
        return big ? (data[i] << 8) | data[i + 1] : (data[i + 1] << 8) | data[i];
    };
    std::string out;
    for (; at + 1 < size; at += 2) {
        uint32_t c = unit(at);
        if (c == 0) break;
        if (c >= 0xD800 && c < 0xE000) {
            if (c >= 0xDC00 || at + 3 >= size) continue;
            const uint32_t low = unit(at + 2);
            if (low < 0xDC00 || low >= 0xE000) continue;
            c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
            at += 2;
        }
        AppendUtf8(out, c);
    }
    return Clean(out);
}

inline uint32_t BigEndian(const uint8_t* p, int bytes) {
    uint32_t value = 0;
    for (int i = 0; i < bytes; ++i) value = (value << 8) | p[i];
    return value;
}

inline uint32_t Syncsafe(const uint8_t* p) {
    return ((p[0] & 0x7Fu) << 21) | ((p[1] & 0x7Fu) << 14) | ((p[2] & 0x7Fu) << 7) | (p[3] & 0x7Fu);
}

// Undoes unsynchronisation: FF 00 was FF.
inline void Resync(std::vector<uint8_t>& data) {
    size_t out = 0;
    for (size_t i = 0; i < data.size(); ++i) {
        data[out++] = data[i];
        if (data[i] == 0xFF && i + 1 < data.size() && data[i + 1] == 0) ++i;
    }
    data.resize(out);
}

// `body` is the tag without its 10-byte header.
inline void ParseV2(std::vector<uint8_t>& body, int version, uint8_t flags, Id3Tags& tags) {
    if (version < 2 || version > 4) return;
    if (version == 2 && (flags & 0x40)) return;  // whole-tag compression, never defined
    if (version < 4 && (flags & 0x80)) Resync(body);

    size_t at = 0;
    if (version > 2 && (flags & 0x40)) {  // extended header
        if (body.size() < 4) return;
        const size_t skip = version == 4 ? Syncsafe(body.data())
                                         : size_t{BigEndian(body.data(), 4)} + 4;
        if (skip > body.size()) return;
        at = skip;
    }

    const size_t id_size = version == 2 ? 3 : 4;
    const size_t header = version == 2 ? 6 : 10;
    const char* const title_id = version == 2 ? "TT2" : "TIT2";
    const char* const artist_id = version == 2 ? "TP1" : "TPE1";

    while (body.size() - at >= header) {
        const uint8_t* frame = body.data() + at;
        if (frame[0] == 0) break;  // padding

        size_t size;
        if (version == 2) {
            size = BigEndian(frame + 3, 3);
        } else if (version == 3 || ((frame[4] | frame[5] | frame[6] | frame[7]) & 0x80)) {
            size = BigEndian(frame + 4, 4);  // some 2.4 writers use plain sizes too
        } else {
            size = Syncsafe(frame + 4);
        }
        if (size > body.size() - at - header) break;
        at += header + size;

        std::string* target = std::memcmp(frame, title_id, id_size) == 0    ? &tags.title
                              : std::memcmp(frame, artist_id, id_size) == 0 ? &tags.artist
                                                                            : nullptr;
        if (!target) continue;

        const uint8_t format = version == 2 ? 0 : frame[9];
        size_t prefix = 0;
        if (version == 3) {
            if (format & 0xC0) continue;  // compressed or encrypted
            if (format & 0x20) prefix = 1;
        } else if (version == 4) {
            if (format & 0x0C) continue;
            if (format & 0x40) prefix += 1;
            if (format & 0x01) prefix += 4;
        }
        if (prefix > size) continue;
        std::vector<uint8_t> data(frame + header + prefix, frame + header + size);
        if (version == 4 && ((format & 0x02) || (flags & 0x80))) Resync(data);
        *target = TextFrame(data.data(), data.size());
    }
}

}  // namespace id3

inline Id3Tags ReadId3Tags(const std::filesystem::path& file) {
    Id3Tags tags;
    std::ifstream input(file, std::ios::binary);
    if (!input) return tags;

    input.seekg(0, std::ios::end);
    const std::streamoff length = input.tellg();
    if (length < 0) return tags;
    input.seekg(0);

    uint8_t head[10] = {};
    if (input.read(reinterpret_cast<char*>(head), 10) && std::memcmp(head, "ID3", 3) == 0) {
        const size_t size = std::min({size_t{id3::Syncsafe(head + 6)},
                                      static_cast<size_t>(length) - 10, id3::kMaxTagBytes});
        std::vector<uint8_t> body(size);
        input.read(reinterpret_cast<char*>(body.data()), static_cast<std::streamsize>(size));
        body.resize(static_cast<size_t>(input.gcount()));
        id3::ParseV2(body, head[3], head[5], tags);
    }

    if ((tags.artist.empty() || tags.title.empty()) && length >= 128) {
        input.clear();
        input.seekg(length - 128);
        uint8_t tail[128];
        if (input.read(reinterpret_cast<char*>(tail), 128) && std::memcmp(tail, "TAG", 3) == 0) {
            if (tags.title.empty()) tags.title = id3::FromBytes(tail + 3, 30);
            if (tags.artist.empty()) tags.artist = id3::FromBytes(tail + 33, 30);
        }
    }
    return tags;
}

// "Artist - Title", or the title alone. Empty without a title: an artist on its
// own says less than the file name does.
inline std::string TagDisplay(const Id3Tags& tags) {
    if (tags.title.empty()) return {};
    return ClipUtf8(tags.artist.empty() ? tags.title : tags.artist + " - " + tags.title);
}

}  // namespace mc::music
