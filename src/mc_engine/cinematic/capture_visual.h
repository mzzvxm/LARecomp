#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "capture_luma.h"

namespace mc::cinematic::capture::visual {

enum Buffer : uint8_t { kFinal, kHdr, kAo, kRefl, kGi, kClass, kMotion, kReflHit, kRoadRefl, kVol, kShafts,
                        kShadowMask, kShadowCar, kShadowRtSun, kShadowContact, kDepth, kMirror, kLocalShadowHit,
                        kToneCurve, kCount };
constexpr uint32_t Bit(Buffer buffer) { return 1u << buffer; }
inline constexpr uint32_t kMaskPage = 0x06ACD000u >> 12;
inline constexpr uint32_t kMaskFormat = 6;
inline constexpr uint32_t kMaskMinWidth = 640;
constexpr bool IsNativeShadowMask(bool is_texture, uint32_t page, uint32_t format, uint32_t width) {
    return is_texture && page == kMaskPage && format == kMaskFormat && width >= kMaskMinWidth;
}
inline constexpr uint32_t kAtmosphereMask = Bit(kVol) | Bit(kShafts);

struct Stream {
    const char* name;
    const char* encoding;
    const char* space;
    uint32_t channels;
    uint32_t channel_bytes;
    uint32_t max_source_bytes;
};
inline constexpr std::array<Stream, kCount> kStreams = {{
    {"final", "u8", "display-srgb", 3, 1, 4},
    {"hdr", "f16le", "linear-scene", 3, 2, 8},
    {"ao", "f16le", "linear-scene", 1, 2, 8},
    {"refl", "f16le", "linear-scene", 3, 2, 8},
    {"gi", "f16le", "linear-scene", 3, 2, 8},
    {"class", "u8", "class-id", 1, 1, 1},
    {"motion", "f16le", "motion-px", 2, 2, 4},
    {"reflhit", "u8", "class-id", 2, 1, 4},
    {"roadrefl", "f16le", "linear-scene", 2, 2, 4},
    {"vol", "f16le", "linear-scene", 3, 2, 8},
    {"shafts", "f16le", "linear-scene", 3, 2, 8},
    {"shadow_mask", "f32le", "visibility", 1, 4, 4},
    {"shadow_car", "f16le", "visibility", 1, 2, 4},
    {"shadow_rt_sun", "u8", "visibility", 1, 1, 4},
    {"shadow_contact", "f16le", "visibility", 1, 2, 4},
    {"depth", "f32le", "view-depth-metres", 1, 4, 4},
    {"mirror", "f16le", "linear-scene", 3, 2, 8},
    {"local_shadow_hit", "f32le", "local-shadow-metres", 4, 4, 16},
    {"tone_curve", "f16le", "linear-rec709-tone-curve-pair", 6, 2, 8},
}};

bool ParseBuffers(std::string_view text, uint32_t& mask);
inline bool ParseRects(std::string_view text, LumaCrop& bounds) {
    if (text.empty()) return false;
    uint32_t x = UINT32_MAX, y = UINT32_MAX, right = 0, bottom = 0;
    for (;;) {
        const size_t separator = text.find(';');
        LumaCrop crop;
        if (!ParseLumaCrop(text.substr(0, separator), crop) ||
            !crop.Fits(UINT32_MAX, UINT32_MAX)) return false;
        x = std::min(x, crop.x);
        y = std::min(y, crop.y);
        right = std::max(right, crop.x + crop.width);
        bottom = std::max(bottom, crop.y + crop.height);
        if (separator == text.npos) break;
        text.remove_prefix(separator + 1);
    }
    bounds = {x, y, right - x, bottom - y};
    return true;
}
LumaCrop ScaleCrop(LumaCrop crop, uint32_t from_w, uint32_t from_h,
                   uint32_t to_w, uint32_t to_h);
inline LumaCrop StreamCrop(uint32_t stream, LumaCrop crop, uint32_t frame_w, uint32_t frame_h,
                           uint32_t source_w, uint32_t source_h) {
    return stream == kMirror ? LumaCrop{0, 0, source_w, source_h}
                             : ScaleCrop(crop, frame_w, frame_h, source_w, source_h);
}
constexpr bool Selected(uint64_t update, uint64_t first, uint32_t every) {
    return update >= first && every && (update - first) % every == 0;
}
constexpr uint32_t FrameMask(bool take_frame, uint64_t update, uint64_t first, uint32_t every, uint32_t mask) {
    return take_frame && Selected(update, first, every) ? mask : 0;
}

// Pairs a hand-over with the present which closes its guest frame. A second
// command list in the same frame reads the same slot; a stale slot is never
// treated as the current frame.
struct FrameStamp {
    uint32_t mask = 0;
    uint64_t first = 0;
    uint64_t update = 0;
    bool tagged = false;
};
constexpr bool ToneCaptureRequested(bool enabled, FrameStamp stamp) {
    return enabled && stamp.tagged && (stamp.mask & Bit(kToneCurve));
}
constexpr bool TonePairMatches(FrameStamp input, FrameStamp output, uint64_t first, uint64_t update,
                               uint64_t input_draw, uint64_t output_draw, uint64_t constants_draw) {
    return input.tagged && output.tagged && (input.mask & Bit(kToneCurve)) && (output.mask & Bit(kToneCurve)) &&
           input.first == first && output.first == first &&
           input.update == update && output.update == update && input_draw != 0 &&
           input_draw == output_draw && input_draw == constants_draw;
}
class FrameMasks {
    static constexpr uint64_t kNone = ~uint64_t{0};
    struct Entry {
        uint64_t frame = kNone;
        FrameStamp stamp;
    };
    mutable std::mutex mutex_;
    std::array<Entry, 256> entries_{};
public:
    void Put(uint64_t frame, FrameStamp stamp) {
        const std::lock_guard lock(mutex_);
        auto& entry = entries_[frame % entries_.size()];
        entry = {frame, stamp};
    }
    FrameStamp Get(uint64_t frame) const {
        const std::lock_guard lock(mutex_);
        const auto& entry = entries_[frame % entries_.size()];
        return entry.frame == frame ? entry.stamp : FrameStamp{};
    }
};
// The stamp paired with the guest frame being recorded, or an untagged stamp.
// The mask selects copies. A skipped frame still has a stamp for provenance.
FrameStamp CurrentFrameStamp(uint32_t required_mask);
constexpr uint64_t Align(uint64_t size, uint32_t alignment) {
    return (size + alignment - 1) / alignment * alignment;
}

enum class Absence : uint8_t { kNone, kOff, kNotUsed, kUnavailable };
enum class Stage : uint8_t { kUnspecified, kRaw, kFiltered, kHistory };
enum class Sampling : uint8_t { kUnspecified, kPoint, kLinear, kMinLinear, kMagLinear, kAnisotropic, kDepthAware, kBilateral };
enum class DepthGrid : uint8_t { kUnspecified, kFull, kReduced, kRotating };

template <typename Format>
constexpr bool CaptureFormatMatches(uint32_t stream, Format format) {
    using F = Format;
    switch (stream) {
    case kShadowMask: case kShadowRtSun: return format == F::R8G8B8A8_UNORM;
    case kShadowCar: return format == F::R16G16_FLOAT;
    case kShadowContact: return format == F::R16_FLOAT || format == F::R16G16_FLOAT;
    case kDepth: return format == F::R32_FLOAT;
    case kMirror: return format == F::R16G16B16A16_FLOAT;
    case kLocalShadowHit: return format == F::R32G32B32A32_FLOAT;
    default: return true;
    }
}
constexpr uint32_t CaptureChannel(Buffer buffer, uint32_t mask_channel) {
    return buffer == kShadowMask ? mask_channel : buffer == kShadowCar ? 2u : buffer == kShadowRtSun ? 1u : 0u;
}
template <typename Image>
struct ContactSource {
    const Image* image;
    Stage stage;
    Sampling sampling;
};
constexpr bool CapturePending(uint32_t requested, uint32_t valid, Buffer buffer) {
    return (requested & Bit(buffer)) && !(valid & Bit(buffer));
}
constexpr Sampling ContactSampling(bool bilateral, bool split, bool low) {
    return bilateral ? Sampling::kBilateral : !split && low ? Sampling::kDepthAware : Sampling::kPoint;
}
constexpr Sampling TermSampling(Buffer buffer) {
    return buffer == kShadowCar ? Sampling::kPoint : buffer == kShadowRtSun ? Sampling::kLinear : Sampling::kUnspecified;
}
constexpr Sampling MaskSampling(uint32_t aniso, bool mag, bool min) {
    return aniso ? Sampling::kAnisotropic : mag != min ? (min ? Sampling::kMinLinear : Sampling::kMagLinear)
         : mag ? Sampling::kLinear : Sampling::kPoint;
}
constexpr bool MaskProductReadable(bool texture, bool depth, bool gamma, bool format) {
    return texture && !depth && !gamma && format;
}
constexpr bool MaskReducedFresh(bool texture, uint64_t made_from, uint64_t writes) {
    return texture && made_from == writes;
}
constexpr bool MaskSlotMatches(uint32_t slot, uint32_t bound) { return slot == bound; }
constexpr bool MaskChannelValid(uint32_t channel) { return channel < 4; }
constexpr bool SameFrame(uint64_t made, uint64_t current) { return made == current; }
constexpr bool MaskProvenance(bool same_frame, bool same_key) { return same_frame && same_key; }
constexpr uint64_t RendererAge(uint64_t current, uint64_t made) { return current - made; }
constexpr Absence TermAbsence(bool enabled, bool read) {
    return !enabled ? Absence::kOff : read ? Absence::kUnavailable : Absence::kNotUsed;
}
constexpr Absence MaskAbsence(bool read) { return TermAbsence(true, read); }
constexpr Absence ContactAbsence(bool enabled, bool gated, bool read) {
    return TermAbsence(enabled && !gated, read);
}
constexpr uint32_t DepthTagMask(bool cabin, uint32_t cabin_bit) { return 7u | (cabin ? cabin_bit : 0u); }
constexpr DepthGrid DepthGridFor(bool full, bool rotating) {
    return full ? DepthGrid::kFull : rotating ? DepthGrid::kRotating : DepthGrid::kReduced;
}
constexpr int64_t ProducedFrame(Buffer buffer, bool age_known, uint64_t frame, uint64_t age) {
    return !age_known || (buffer == kMirror && age != 0) ? INT64_MIN : int64_t(frame) - int64_t(age);
}
constexpr int64_t MirrorProducedFrame(FrameStamp origin, uint64_t take_first, uint64_t update, uint64_t renderer_age) {
    if (origin.tagged && origin.first == take_first && origin.update >= take_first && origin.update <= update &&
        origin.update - take_first <= uint64_t(INT64_MAX)) return int64_t(origin.update - take_first);
    if (renderer_age == 0 && update >= take_first && update - take_first <= uint64_t(INT64_MAX))
        return int64_t(update - take_first);
    return INT64_MIN;
}

struct Plane {
    LumaCrop crop;
    uint32_t width = 0, height = 0;  // uncropped source
    uint32_t row_pitch = 0, pixel_bytes = 0, channel_offset = 0;
    uint64_t offset = 0;            // from the start of the packed readback
    bool swap_rb = false;
    bool alternate = false;       // an alternate renderer target with different signal semantics
    int64_t produced_frame = INT64_MIN;  // relative to the take; may predate frame zero
    Stage stage = Stage::kUnspecified;
    uint32_t depth_tag_mask = 7;
    Sampling sampling = Sampling::kUnspecified;
    uint32_t frame_width = 0, frame_height = 0;
    DepthGrid depth_grid = DepthGrid::kUnspecified;
    uint32_t depth_phase = 0;
    uint32_t render_width = 0, render_height = 0;
    uint64_t renderer_age = UINT64_MAX;
    uint64_t draw_serial = 0;  // paired tone capture only; zero means no draw
};
struct ToneCurveCaptureConstants {
    uint64_t draw_serial = 0;
    uint32_t curve = 0;
    float grey = 0.0f, peak = 0.0f, paper_white = 0.0f;
    float white_squared = 0.0f, brightness = 0.0f;
    bool hdr = false;
    float knee = 0.0f, highlights = 0.0f;
};
struct Frame {
    uint64_t index = 0;
    uint32_t empty = 0;  // explicitly gated streams, distinct from missing readbacks
    std::array<Plane, kCount> planes{};
    std::array<Absence, kCount> absent{};
    Plane tone_output;
    ToneCurveCaptureConstants tone_constants;
};

constexpr void RecordUnavailable(Frame& frame, uint32_t requested) {
    for (size_t i = kFinal + 1; i < kCount; ++i) {
        const auto bit = Bit(static_cast<Buffer>(i));
        if ((requested & bit) && !(frame.empty & bit) && !frame.planes[i].crop.width &&
            frame.absent[i] == Absence::kNone) {
            frame.absent[i] = Absence::kUnavailable;
        }
    }
}

// An overlay-only snapshot is provisional until a sample with positive
// reflection weight survives the frame's depth test.
constexpr void VerifyMirrorOverlay(Frame& frame, const uint64_t* covered_samples) {
    auto& plane = frame.planes[kMirror];
    if (covered_samples && *covered_samples != 0 && plane.pixel_bytes) return;
    plane = {};
    frame.absent[kMirror] = covered_samples && *covered_samples == 0 ? Absence::kNotUsed : Absence::kUnavailable;
}

// A backend can return a zero for a query it never ran. Read it only
// when the frame fence proves that the measurement ran.
constexpr void ReadMirrorOverlay(Frame& frame, bool frame_completed, auto read) {
    VerifyMirrorOverlay(frame, frame_completed ? read() : nullptr);
}

Plane Place(LumaCrop crop, uint32_t width, uint32_t height, uint32_t pixel_bytes,
            uint32_t channel_offset, bool swap_rb, uint64_t& end);

class Writer {
public:
    void Reset(const std::filesystem::path& take);
    bool Write(const Frame& frame, std::span<const uint8_t> data, std::string& why);
    bool Finish(std::string& why);

private:
    struct Written {
        struct Missing { uint64_t frame; Absence reason; };
        struct Origin { uint64_t frame; int64_t produced_frame; Stage stage; DepthGrid depth_grid; uint32_t depth_phase; uint64_t renderer_age; };
        Plane plane;
        std::vector<uint64_t> frames;
        std::vector<uint64_t> empty_frames;
        std::vector<Missing> missing;
        std::vector<Origin> origins;
        std::vector<ToneCurveCaptureConstants> tone_constants;
    };
    std::filesystem::path root_;
    std::array<Written, kCount> streams_;
    std::vector<uint8_t> row_;
};

}  // namespace mc::cinematic::capture::visual
