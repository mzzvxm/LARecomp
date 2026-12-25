// What the mod loader's picture decoder accepts and refuses. Every file is made here.
// No game and no SDK: cmake --build <build dir> --target larecomp_picture_decode_test, then run it (exit 0 = passed).
#include "texture.h"

#include <cstdio>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;
using mc::modloader::DecodeImageRGBA;

int failures = 0;
#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("FAILED line %d: %s\n", __LINE__, #condition);    \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

void Add(Bytes& out, std::initializer_list<int> bytes) {
    for (int b : bytes) out.push_back(static_cast<uint8_t>(b));
}
void Le(Bytes& out, uint32_t value, int count) {
    for (int i = 0; i < count; ++i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
void Be(Bytes& out, uint32_t value, int count) {
    for (int i = count - 1; i >= 0; --i) out.push_back(static_cast<uint8_t>(value >> (8 * i)));
}

// Every test picture is this one: width x height, RGB, pixel (x, y) = (x * 40, y * 60, 200).
Bytes Expected(int width, int height) {
    Bytes out;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) Add(out, {(x * 40) & 255, (y * 60) & 255, 200, 255});
    }
    return out;
}

void Chunk(Bytes& out, const char* type, const Bytes& body) {
    Be(out, static_cast<uint32_t>(body.size()), 4);
    Bytes checked(type, type + 4);
    checked.insert(checked.end(), body.begin(), body.end());
    uint32_t crc = 0xFFFFFFFFu;
    for (uint8_t b : checked) {
        crc ^= b;
        for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    out.insert(out.end(), checked.begin(), checked.end());
    Be(out, ~crc, 4);
}

// A PNG whose data is one stored deflate block.
Bytes Png(uint32_t width, uint32_t height, const Bytes& pixels) {
    Bytes rows;
    for (uint32_t y = 0; y < height && !pixels.empty(); ++y) {
        rows.push_back(0);
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t* p = &pixels[(y * width + x) * 4];
            Add(rows, {p[0], p[1], p[2]});
        }
    }
    Bytes data{0x78, 0x01, 0x01};
    Le(data, static_cast<uint32_t>(rows.size()), 2);
    Le(data, ~static_cast<uint32_t>(rows.size()), 2);
    data.insert(data.end(), rows.begin(), rows.end());
    uint32_t a = 1, b = 0;
    for (uint8_t v : rows) {
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    Be(data, (b << 16) | a, 4);

    Bytes out{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    Bytes header;
    Be(header, width, 4);
    Be(header, height, 4);
    Add(header, {8, 2, 0, 0, 0});
    Chunk(out, "IHDR", header);
    Chunk(out, "IDAT", data);
    Chunk(out, "IEND", {});
    return out;
}

// A 24-bit BMP, rows padded to four bytes: bottom row first, or top row first with a negative height.
Bytes Bmp(int width, int height, const Bytes& pixels, bool top_down = false) {
    const int pad = (4 - (width * 3) % 4) % 4;
    Bytes out{'B', 'M'};
    Le(out, static_cast<uint32_t>(54 + (width * 3 + pad) * height), 4);
    Le(out, 0, 4);
    Le(out, 54, 4);
    Le(out, 40, 4);
    Le(out, static_cast<uint32_t>(width), 4);
    Le(out, static_cast<uint32_t>(top_down ? -height : height), 4);
    Le(out, 1, 2);
    Le(out, 24, 2);
    for (int i = 0; i < 6; ++i) Le(out, 0, 4);
    for (int row = 0; row < height && !pixels.empty(); ++row) {
        const int y = top_down ? row : height - 1 - row;
        for (int x = 0; x < width; ++x) {
            const uint8_t* p = &pixels[static_cast<size_t>(y * width + x) * 4];
            Add(out, {p[2], p[1], p[0]});
        }
        out.insert(out.end(), static_cast<size_t>(pad), 0);
    }
    return out;
}

// A 24-bit TGA, top row first; run-length encoded as literal packets when asked.
Bytes Tga(int width, int height, const Bytes& pixels, bool packed) {
    Bytes out{0, 0, static_cast<uint8_t>(packed ? 10 : 2), 0, 0, 0, 0, 0};
    Le(out, 0, 4);
    Le(out, static_cast<uint32_t>(width), 2);
    Le(out, static_cast<uint32_t>(height), 2);
    Add(out, {24, 0x20});
    for (size_t i = 0; i < pixels.size(); i += 4) {
        if (packed) out.push_back(0);
        Add(out, {pixels[i + 2], pixels[i + 1], pixels[i]});
    }
    return out;
}

// An 8 x 8 grey baseline JPEG with a single DC coefficient, which makes every pixel 192.
Bytes Jpeg(int width, int height) {
    Bytes out{0xFF, 0xD8, 0xFF, 0xDB, 0, 67, 0};
    out.insert(out.end(), 64, 1);
    Add(out, {0xFF, 0xC0, 0, 11, 8});
    Be(out, static_cast<uint32_t>(height), 2);
    Be(out, static_cast<uint32_t>(width), 2);
    Add(out, {1, 1, 0x11, 0});
    for (int table : {0x00, 0x10}) {  // one code of one bit each: DC category 10, AC end of block
        Add(out, {0xFF, 0xC4, 0, 20, table, 1});
        out.insert(out.end(), 15, 0);
        out.push_back(table == 0 ? 10 : 0);
    }
    Add(out, {0xFF, 0xDA, 0, 8, 1, 1, 0, 0, 63, 0, 0x40, 0x0F, 0xFF, 0xD9});
    return out;
}

// A 16 x 8 grey progressive JPEG of DC scans, each the same: the left block is 192, the right one 255.
Bytes ProgressiveJpeg(int scans = 1) {
    Bytes out{0xFF, 0xD8, 0xFF, 0xDB, 0, 67, 0};
    out.insert(out.end(), 64, 1);
    Add(out, {0xFF, 0xC2, 0, 11, 8, 0, 8, 0, 16, 1, 1, 0x11, 0});
    Add(out, {0xFF, 0xC4, 0, 20, 0, 1});
    out.insert(out.end(), 15, 0);
    out.push_back(10);
    for (int i = 0; i < scans; ++i) Add(out, {0xFF, 0xDA, 0, 8, 1, 1, 0, 0, 0, 0, 0x40, 0x08, 0x03});
    Add(out, {0xFF, 0xD9});
    return out;
}

Bytes Decode(const Bytes& file, int& width, int& height) {
    return DecodeImageRGBA(file.data(), file.size(), width, height);
}

bool Refused(const Bytes& file) {
    int width = -1, height = -1;
    const bool empty = Decode(file, width, height).empty() && width == 0 && height == 0;
    return empty && mc::modloader::DecodePicture(file).rgba.empty();
}

bool SizeAgrees(const Bytes& file) {
    int width = -1, height = -1;
    const Bytes pixels = Decode(file, width, height);
    return width >= 0 && height >= 0 && pixels.size() == static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
}

void GoodAndDamaged(const char* name, const Bytes& file, int width, int height, const Bytes& expected) {
    int w = 0, h = 0;
    const Bytes got = Decode(file, w, h);
    if (got != expected || w != width || h != height) {
        std::printf("FAILED %s: decoded %d x %d, %zu bytes\n", name, w, h, got.size());
        ++failures;
    }
    CHECK(mc::modloader::DecodePicture(file).rgba == expected);
    // Cut short at every length. Some still make a picture, as they always have. None may crash, read past the
    // file (run it under AddressSanitizer; every copy is exactly as long as its file) or lie about its size.
    for (size_t size = 0; size < file.size(); ++size) {
        const Bytes cut(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(size));
        if (!SizeAgrees(cut)) {
            std::printf("FAILED %s: size and pixels disagree when cut to %zu bytes\n", name, size);
            ++failures;
            break;
        }
    }
    // Changed bytes, held to the same.
    uint32_t seed = 1;
    const auto next = [&seed] { return (seed = seed * 1103515245u + 12345u) >> 16; };
    for (int i = 0; i < 3000; ++i) {
        Bytes changed = file;
        for (uint32_t k = next() % 4 + 1; k != 0; --k) changed[next() % changed.size()] = static_cast<uint8_t>(next());
        if (!SizeAgrees(changed)) {
            std::printf("FAILED %s: size and pixels disagree\n", name);
            ++failures;
            break;
        }
    }
    // Bytes after the picture, as a TGA footer or an editor's own data, do not refuse it.
    for (size_t extra : {size_t{26}, size_t{4000}}) {
        Bytes longer = file;
        longer.insert(longer.end(), extra, 0x5A);
        int lw = 0, lh = 0;
        CHECK(Decode(longer, lw, lh) == expected);
    }
    Bytes unsigned_file = file;
    unsigned_file[0] ^= 0x55;
    unsigned_file[1] ^= 0x55;
    CHECK(Refused(unsigned_file));
}

}  // namespace

int main() {
    const int w = 5, h = 3;
    const Bytes expected = Expected(w, h);
    GoodAndDamaged("png", Png(w, h, expected), w, h, expected);
    GoodAndDamaged("bmp", Bmp(w, h, expected), w, h, expected);
    GoodAndDamaged("tga", Tga(w, h, expected, false), w, h, expected);
    GoodAndDamaged("tga rle", Tga(w, h, expected, true), w, h, expected);
    Bytes grey(8 * 8 * 4, 192);
    for (size_t i = 3; i < grey.size(); i += 4) grey[i] = 255;
    GoodAndDamaged("jpeg", Jpeg(8, 8), 8, 8, grey);
    Bytes halves(16 * 8 * 4, 255);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            for (int c = 0; c < 3; ++c) halves[static_cast<size_t>((y * 16 + x) * 4 + c)] = 192;
        }
    }
    GoodAndDamaged("progressive jpeg", ProgressiveJpeg(), 16, 8, halves);
    int pw = 0, ph = 0;
    Bytes unended = ProgressiveJpeg();
    unended.resize(unended.size() - 2);
    CHECK(Decode(unended, pw, ph) == halves);
    CHECK(Decode(ProgressiveJpeg(200), pw, ph) == halves);
    CHECK(Refused(ProgressiveJpeg(201)));

    const Bytes top_down = Bmp(w, h, expected, true);
    GoodAndDamaged("top-down bmp", top_down, w, h, expected);
    int dw = 0, dh = 0;
    CHECK(mc::modloader::ImageDimensions(top_down.data(), top_down.size(), dw, dh) && dw == w && dh == h);

    // Files that are short at the very end and have always decoded: a JPEG without its end marker, a BMP without
    // the padding after its last row, a PNG without the checksum of its last chunk.
    const auto without = [](Bytes file, size_t bytes) {
        file.resize(file.size() - bytes);
        return file;
    };
    int sw = 0, sh = 0;
    CHECK(Decode(without(Jpeg(8, 8), 2), sw, sh) == grey);
    CHECK(Decode(without(Bmp(w, h, expected), 1), sw, sh) == expected);
    CHECK(Decode(without(Png(w, h, expected), 4), sw, sh) == expected);

    // Sizes above the limits: a side over 16384, or more pixels than 8192 x 8192.
    for (const auto& [wide, high] : {std::pair<int, int>{20000, 4}, {4, 20000}, {16000, 16000}, {8193, 8192}}) {
        CHECK(Refused(Bmp(wide, high, {}, true)));
        CHECK(Refused(Png(static_cast<uint32_t>(wide), static_cast<uint32_t>(high), {})));
        CHECK(Refused(Bmp(wide, high, {})));
        CHECK(Refused(Tga(wide, high, {}, false)));
        CHECK(Refused(Jpeg(wide, high)));
    }

    // Formats that are not built in: GIF, PSD, PNM, Radiance HDR.
    CHECK(Refused({'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0, 0,    0,    0, 0xFF, 0xFF, 0xFF, 0x2C,
                   0,   0,   0,   0,   1,   0,   1, 0, 0, 2,    2, 0x44, 1, 0, 0x3B}));
    CHECK(Refused({'8', 'B', 'P', 'S', 0, 1, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 1, 0, 0, 0, 1,
                   0,   8,   0,   3,   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3}));
    CHECK(Refused({'P', '6', '\n', '1', ' ', '1', '\n', '2', '5', '5', '\n', 1, 2, 3}));
    CHECK(Refused({'#', '?', 'R', 'A', 'D', 'I', 'A', 'N', 'C', 'E', '\n'}));

    // A model whose pictures partly decode says so; one with none that decode fails.
    mc::modloader::Mesh mesh;
    mesh.vertices.resize(6);
    mesh.parts.resize(2);
    mesh.parts[0].vertex_count = 3;
    mesh.parts[0].image = 0;
    mesh.parts[1].first_vertex = 3;
    mesh.parts[1].vertex_count = 3;
    mesh.parts[1].image = 1;
    mesh.images = {Png(w, h, expected), Bytes{1, 2, 3, 4, 5}};
    mc::modloader::Image atlas;
    std::string error = "stale";
    mc::modloader::Mesh partly = mesh;
    CHECK(mc::modloader::BuildMeshAtlas(partly, 64, atlas, error) && error.find("1 of the model's 2") == 0);
    mc::modloader::Mesh whole = mesh;
    whole.images[1] = whole.images[0];
    CHECK(mc::modloader::BuildMeshAtlas(whole, 64, atlas, error) && error.empty());
    mesh.images[0] = mesh.images[1];
    CHECK(!mc::modloader::BuildMeshAtlas(mesh, 64, atlas, error) && !error.empty());

    std::printf(failures == 0 ? "picture decode: passed\n" : "picture decode: %d failed\n", failures);
    return failures == 0 ? 0 : 1;
}
