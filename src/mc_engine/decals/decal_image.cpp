#include "decal_image.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "../modloader/texture.h"
#include "decal_format.h"

namespace larecomp::decals {
namespace {

using mc::modloader::Image;

constexpr size_t kMaxFileBytes = 64u << 20;
constexpr int kMaxSide = 8192;
// Clear pixels all round: the picture's edge must not smear when a layer's
// rectangle reaches past it.
constexpr uint32_t kMargin = 2;

uint32_t Le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

// One axis of an area-average resample.
struct Span {
    uint32_t first = 0;
    std::vector<float> weights;
};

std::vector<Span> Spans(uint32_t from, uint32_t to) {
    std::vector<Span> out(to);
    const double scale = double(from) / to;
    const double reach = std::max(1.0, scale) * 0.5;
    for (uint32_t i = 0; i < to; ++i) {
        const double centre = (i + 0.5) * scale;
        Span& s = out[i];
        const int lo = std::max(0, int(std::floor(centre - reach - 0.5)));
        const int hi = std::min(int(from) - 1, int(std::ceil(centre + reach - 0.5)));
        s.first = uint32_t(lo);
        double sum = 0;
        for (int k = lo; k <= hi; ++k) {
            // Shrinking: how much of the source pixel is covered. Growing: linear.
            const double w =
                scale > 1.0
                    ? std::max(0.0, std::min(k + 1.0, centre + reach) - std::max(double(k), centre - reach))
                    : std::max(0.0, 1.0 - std::abs(k + 0.5 - centre));
            s.weights.push_back(float(w));
            sum += w;
        }
        if (sum <= 0) {
            s.weights.assign(1, 1.0f);
            s.first = uint32_t(std::clamp(int(centre), 0, int(from) - 1));
            sum = 1;
        }
        for (float& w : s.weights) w = float(w / sum);
    }
    return out;
}

// Colour weighted by alpha, so clear pixels do not darken the edge.
void Resample(const Image& in, uint32_t w, uint32_t h, Image& out) {
    const auto xs = Spans(in.width, w), ys = Spans(in.height, h);
    std::vector<float> rows(size_t(w) * in.height * 4);
    for (uint32_t y = 0; y < in.height; ++y) {
        const uint8_t* src = in.rgba.data() + size_t(y) * in.width * 4;
        for (uint32_t x = 0; x < w; ++x) {
            float* d = rows.data() + (size_t(y) * w + x) * 4;
            for (size_t k = 0; k < xs[x].weights.size(); ++k) {
                const uint8_t* p = src + (xs[x].first + k) * 4;
                const float a = p[3] * xs[x].weights[k];
                d[0] += p[0] * a;
                d[1] += p[1] * a;
                d[2] += p[2] * a;
                d[3] += a;
            }
        }
    }
    out.width = w;
    out.height = h;
    out.rgba.assign(size_t(w) * h * 4, 0);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            float c[4] = {};
            for (size_t k = 0; k < ys[y].weights.size(); ++k) {
                const float* p = rows.data() + (size_t(ys[y].first + k) * w + x) * 4;
                for (int i = 0; i < 4; ++i) c[i] += p[i] * ys[y].weights[k];
            }
            if (c[3] < 0.5f) continue;
            uint8_t* d = out.rgba.data() + (size_t(y) * w + x) * 4;
            for (int i = 0; i < 3; ++i) d[i] = uint8_t(std::clamp(c[i] / c[3] + 0.5f, 0.0f, 255.0f));
            d[3] = uint8_t(std::clamp(c[3] + 0.5f, 0.0f, 255.0f));
        }
    }
}

// Clear pixels next to the picture take its colour: the game filters colour and alpha
// apart, and black there would draw a dark rim.
void Bleed(Image& image, int passes) {
    const int w = int(image.width), h = int(image.height);
    std::vector<uint8_t> known(size_t(w) * h);
    for (size_t i = 0; i < known.size(); ++i) known[i] = image.rgba[i * 4 + 3] != 0;
    for (int pass = 0; pass < passes; ++pass) {
        std::vector<uint8_t> next = known;
        bool any = false;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t at = size_t(y) * w + x;
                if (known[at]) continue;
                int sum[3] = {}, n = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx, ny = y + dy;
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                        const size_t from = size_t(ny) * w + nx;
                        if (!known[from]) continue;
                        for (int i = 0; i < 3; ++i) sum[i] += image.rgba[from * 4 + i];
                        ++n;
                    }
                }
                if (!n) continue;
                for (int i = 0; i < 3; ++i) image.rgba[at * 4 + i] = uint8_t(sum[i] / n);
                next[at] = 1;
                any = true;
            }
        }
        known.swap(next);
        if (!any) break;
    }
}

void Compress(const Image& image, std::vector<uint8_t>& blocks) {
    mc::modloader::CompressBlocks(image, mc::modloader::BlockFormat::kBc3, blocks);
}

// A 512 x 512 DXT5 .dds is taken as it is: that is how a saved decal is written, and
// compressing it again would make it another picture.
bool TakeDds(const std::vector<uint8_t>& file, std::vector<uint8_t>& picture) {
    if (file.size() < 128 + kPictureBytes || std::memcmp(file.data(), "DDS ", 4) != 0) return false;
    if (Le32(file.data() + 12) != kSide || Le32(file.data() + 16) != kSide) return false;
    if (std::memcmp(file.data() + 84, "DXT5", 4) != 0) return false;
    picture.assign(file.begin() + 128, file.begin() + 128 + ptrdiff_t(kPictureBytes));
    return true;
}

}  // namespace

bool PictureFromFile(const std::vector<uint8_t>& file, std::vector<uint8_t>& picture,
                     std::string& error) {
    if (file.empty() || file.size() > kMaxFileBytes) {
        error = "the file is empty or larger than 64 MB";
        return false;
    }
    if (TakeDds(file, picture)) return true;
    int w = 0, h = 0;
    if (mc::modloader::ImageDimensions(file.data(), file.size(), w, h) && (w > kMaxSide || h > kMaxSide)) {
        error = "the picture is larger than 8192 pixels";
        return false;
    }
    const Image source = mc::modloader::DecodePicture(file);
    if (source.empty()) {
        error = "not a picture the game can read";
        return false;
    }
    if (source.width > uint32_t(kMaxSide) || source.height > uint32_t(kMaxSide)) {
        error = "the picture is larger than 8192 pixels";
        return false;
    }
    const uint32_t room = kSide - 2 * kMargin;
    const uint32_t longest = std::max(source.width, source.height);
    const uint32_t fit_w = std::max(1u, uint32_t(uint64_t(source.width) * room / longest));
    const uint32_t fit_h = std::max(1u, uint32_t(uint64_t(source.height) * room / longest));
    Image fitted;
    Resample(source, fit_w, fit_h, fitted);
    Image square;
    square.width = square.height = kSide;
    square.rgba.assign(size_t(kSide) * kSide * 4, 0);
    const uint32_t at_x = (kSide - fit_w) / 2, at_y = (kSide - fit_h) / 2;
    for (uint32_t y = 0; y < fit_h; ++y)
        std::memcpy(square.rgba.data() + (size_t(at_y + y) * kSide + at_x) * 4,
                    fitted.rgba.data() + size_t(y) * fit_w * 4, size_t(fit_w) * 4);
    Bleed(square, 8);
    Compress(square, picture);
    return picture.size() == kPictureBytes;
}

std::vector<uint8_t> PlaceholderPicture() {
    Image image;
    image.width = image.height = kSide;
    image.rgba.assign(size_t(kSide) * kSide * 4, 0);
    for (int y = 0; y < int(kSide); ++y) {
        for (int x = 0; x < int(kSide); ++x) {
            const int cx = std::abs(x - 256), cy = std::abs(y - 256);
            const int edge = std::max(cx, cy);
            const bool frame = edge >= 206 && edge < 230 && ((cx > cy ? y : x) / 38) % 2 == 0;
            const bool plus = (cx < 14 && cy < 92) || (cy < 14 && cx < 92);
            if (!frame && !plus) continue;
            uint8_t* p = image.rgba.data() + (size_t(y) * kSide + x) * 4;
            p[0] = p[1] = p[2] = p[3] = 255;
        }
    }
    Bleed(image, 8);
    std::vector<uint8_t> picture;
    Compress(image, picture);
    return picture;
}

void DecodeBc3(const uint8_t* blocks, uint32_t width, uint32_t height, std::vector<uint8_t>& rgba) {
    rgba.assign(size_t(width) * height * 4, 0);
    for (uint32_t by = 0; by < height / 4; ++by) {
        for (uint32_t bx = 0; bx < width / 4; ++bx) {
            const uint8_t* b = blocks + (size_t(by) * (width / 4) + bx) * kBlock;
            uint32_t alpha[8] = {b[0], b[1]};
            if (alpha[0] > alpha[1]) {
                for (uint32_t i = 1; i < 7; ++i) alpha[i + 1] = ((7 - i) * alpha[0] + i * alpha[1]) / 7;
            } else {
                for (uint32_t i = 1; i < 5; ++i) alpha[i + 1] = ((5 - i) * alpha[0] + i * alpha[1]) / 5;
                alpha[6] = 0;
                alpha[7] = 255;
            }
            uint64_t abits = 0;
            for (int i = 0; i < 6; ++i) abits |= uint64_t(b[2 + i]) << (8 * i);
            const uint32_t c0 = b[8] | (uint32_t(b[9]) << 8), c1 = b[10] | (uint32_t(b[11]) << 8);
            uint32_t colour[4][3];
            const auto widen = [](uint32_t c, uint32_t* out) {
                const uint32_t r = c >> 11, g = (c >> 5) & 63, bl = c & 31;
                out[0] = (r << 3) | (r >> 2);
                out[1] = (g << 2) | (g >> 4);
                out[2] = (bl << 3) | (bl >> 2);
            };
            widen(c0, colour[0]);
            widen(c1, colour[1]);
            for (int i = 0; i < 3; ++i) {
                colour[2][i] = (2 * colour[0][i] + colour[1][i]) / 3;
                colour[3][i] = (colour[0][i] + 2 * colour[1][i]) / 3;
            }
            const uint32_t cbits = Le32(b + 12);
            for (uint32_t t = 0; t < 16; ++t) {
                uint8_t* p = rgba.data() + (size_t(by * 4 + t / 4) * width + bx * 4 + t % 4) * 4;
                const uint32_t* c = colour[(cbits >> (2 * t)) & 3];
                p[0] = uint8_t(c[0]);
                p[1] = uint8_t(c[1]);
                p[2] = uint8_t(c[2]);
                p[3] = uint8_t(alpha[(abits >> (3 * t)) & 7]);
            }
        }
    }
}

bool BuildTex(const std::vector<uint8_t>& picture, std::vector<uint8_t>& tex) {
    if (picture.size() != kPictureBytes) return false;
    tex.assign(kTexBytes, 0);
    Image level;
    level.width = level.height = kSide;
    DecodeBc3(picture.data(), kSide, kSide, level.rgba);
    std::vector<uint8_t> blocks = picture;
    for (uint32_t l = 0; l < kShapeLevels; ++l) {
        const uint32_t side = kSide >> l, count = side / 4;
        if (l) {
            Image half;
            Resample(level, side, side, half);
            Bleed(half, 4);
            Compress(half, blocks);
            level = std::move(half);
        }
        for (uint32_t y = 0; y < count; ++y)
            for (uint32_t x = 0; x < count; ++x)
                CopyBlockSwapped(blocks.data() + (size_t(y) * count + x) * kBlock,
                                 tex.data() + ShapeBlockOffset(l, x, y));
        if (side == kIconSide)
            for (uint32_t y = 0; y < count; ++y)
                for (uint32_t x = 0; x < count; ++x)
                    CopyBlockSwapped(blocks.data() + (size_t(y) * count + x) * kBlock,
                                     tex.data() + kShapeBytes + size_t(TiledBlock(x, y, 32)) * kBlock);
    }
    return true;
}

std::vector<uint8_t> PictureToDds(const std::vector<uint8_t>& picture) {
    std::vector<uint8_t> out(128, 0);
    const auto put = [&](size_t at, uint32_t v) {
        for (int i = 0; i < 4; ++i) out[at + i] = uint8_t(v >> (8 * i));
    };
    std::memcpy(out.data(), "DDS ", 4);
    put(4, 124);
    put(8, 0x81007);  // caps, height, width, pixel format, linear size
    put(12, kSide);
    put(16, kSide);
    put(20, uint32_t(kPictureBytes));
    put(76, 32);
    put(80, 4);  // fourcc
    std::memcpy(out.data() + 84, "DXT5", 4);
    put(108, 0x1000);  // texture
    out.insert(out.end(), picture.begin(), picture.end());
    return out;
}

bool MakePreview(const std::vector<uint8_t>& picture, uint32_t max_w, uint32_t max_h, Preview& out) {
    if (picture.size() != kPictureBytes || !max_w || !max_h) return false;
    std::vector<uint8_t> rgba;
    DecodeBc3(picture.data(), kSide, kSide, rgba);
    uint32_t x0 = kSide, y0 = kSide, x1 = 0, y1 = 0;
    for (uint32_t y = 0; y < kSide; ++y) {
        for (uint32_t x = 0; x < kSide; ++x) {
            if (rgba[(size_t(y) * kSide + x) * 4 + 3] < 8) continue;
            x0 = std::min(x0, x), y0 = std::min(y0, y);
            x1 = std::max(x1, x + 1), y1 = std::max(y1, y + 1);
        }
    }
    if (x0 >= x1) return false;
    Image cut;
    cut.width = x1 - x0;
    cut.height = y1 - y0;
    cut.rgba.resize(size_t(cut.width) * cut.height * 4);
    for (uint32_t y = 0; y < cut.height; ++y)
        std::memcpy(cut.rgba.data() + size_t(y) * cut.width * 4,
                    rgba.data() + (size_t(y0 + y) * kSide + x0) * 4, size_t(cut.width) * 4);
    const double scale = std::min({1.0, double(max_w) / cut.width, double(max_h) / cut.height});
    out.width = std::max(1u, uint32_t(cut.width * scale + 0.5));
    out.height = std::max(1u, uint32_t(cut.height * scale + 0.5));
    if (scale < 1.0) {
        Image small;
        Resample(cut, out.width, out.height, small);
        out.rgba = std::move(small.rgba);
    } else {
        out.rgba = std::move(cut.rgba);
    }
    return true;
}

bool PictureSize(const std::vector<uint8_t>& file, uint32_t& width, uint32_t& height) {
    if (file.size() >= 128 && std::memcmp(file.data(), "DDS ", 4) == 0) {
        height = Le32(file.data() + 12);
        width = Le32(file.data() + 16);
        return width && height;
    }
    int w = 0, h = 0;
    if (!mc::modloader::ImageDimensions(file.data(), file.size(), w, h) || w <= 0 || h <= 0) return false;
    width = uint32_t(w);
    height = uint32_t(h);
    return true;
}

}  // namespace larecomp::decals
