#include "capture_visual.h"
#include "tone_curve_pair.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>

#include "../../gpu/gbuffer_types.h"
#include "../../gpu/capture_final_rules.h"

namespace capture = mc::cinematic::capture;
namespace vis = capture::visual;
namespace fs = std::filesystem;
using SurfaceClass = mcla::gpu::gbuffer::SurfaceClass;
using uint = uint32_t;
#define GB_CLASS_NONE uint(SurfaceClass::kNone)
#define GB_CLASS_ROAD uint(SurfaceClass::kRoad)
#define GB_CLASS_WET_ROAD uint(SurfaceClass::kWetRoad)
#define GB_CLASS_FOLIAGE uint(SurfaceClass::kFoliage)
#define GB_CLASS_INTERIOR uint(SurfaceClass::kInterior)
#define GB_CLASS_GLASS uint(SurfaceClass::kGlass)
#define GB_CLASS_PAINT uint(SurfaceClass::kPaint)
#define GB_CLASS_CHROME uint(SurfaceClass::kChrome)
#define GB_CLASS_METAL uint(SurfaceClass::kMetal)
#define GB_CLASS_EMISSIVE uint(SurfaceClass::kEmissive)
#define GB_CLASS_WATER uint(SurfaceClass::kWater)
#define GB_FLAG_VEHICLE mcla::gpu::gbuffer::kMaterialFlagVehicle
#define GB_FLAG_SSR mcla::gpu::gbuffer::kMaterialFlagSsr
#include "../../gpu/hlsl/visual_class.hlsli"
using std::max;
using std::round;
inline float saturate(float x) { return std::clamp(x, 0.0f, 1.0f); }
#include "../../gpu/hlsl/reflhit.hlsli"

namespace {
int checks, failed;

void Check(bool condition, const char* label) {
    ++checks;
    if (!condition) {
        ++failed;
        if (failed <= 12) std::cerr << "FAIL " << label << '\n';
    }
}

void FinalCapturePlan() {
    enum class Format { kBgra8, kRgba8, kRgb10, kHdr10 };
    using mcla::gpu::capture_final::MakePlan;
    using mcla::gpu::capture_final::MakeOverlaySourcePlan;
    using mcla::gpu::capture_final::OverlaySourceKind;
    const auto hdr = MakePlan(true, false, true, Format::kBgra8, Format::kBgra8);
    Check(!hdr.reject_legacy && !hdr.final && !hdr.bgra, "HDR omits SDR final output");
    const auto rejected = MakePlan(true, true, true, Format::kBgra8, Format::kBgra8);
    Check(rejected.reject_legacy && !rejected.final, "HDR rejects legacy final output");
    const auto sdr = MakePlan(false, false, true, Format::kBgra8, Format::kBgra8);
    Check(sdr.final && sdr.format == Format::kBgra8 && sdr.bgra,
          "SDR after HDR uses the SDR target format and BGRA metadata");
    const auto rgba = MakePlan(false, true, false, Format::kRgba8, Format::kBgra8);
    Check(!rgba.reject_legacy && rgba.final && rgba.format == Format::kRgba8 && !rgba.bgra,
          "legacy SDR uses the SDR target format and RGBA metadata");
    const auto unused = MakePlan(false, false, false, Format::kBgra8, Format::kBgra8);
    Check(!unused.final && !unused.reject_legacy, "unrequested SDR final is absent");
    const auto plain_sdr = MakeOverlaySourcePlan(false, false, true, true, Format::kBgra8,
                                                 Format::kBgra8, Format::kBgra8);
    Check(!plain_sdr.reject_legacy && !plain_sdr.reject_no_transfer_source &&
              plain_sdr.source == OverlaySourceKind::kSwapChain &&
              plain_sdr.format == Format::kBgra8 && plain_sdr.bgra,
          "plain SDR with transfer-source support reads the BGRA8 swap chain image");
    const auto no_transfer =
        MakeOverlaySourcePlan(false, false, true, false, Format::kBgra8, Format::kBgra8,
                              Format::kBgra8);
    Check(!no_transfer.reject_legacy && no_transfer.reject_no_transfer_source &&
              no_transfer.source == OverlaySourceKind::kNone,
          "plain SDR without transfer-source support refuses the overlay readback");
    const auto transported_sdr = MakeOverlaySourcePlan(false, true, true, false, Format::kBgra8,
                                                       Format::kRgb10, Format::kBgra8);
    Check(!transported_sdr.reject_legacy && !transported_sdr.reject_no_transfer_source &&
              transported_sdr.source == OverlaySourceKind::kSdrTransportImage &&
              transported_sdr.format == Format::kBgra8 && transported_sdr.bgra,
          "SDR carried in RGB10A2 reads the 8-bit intermediate, not RGB10A2");
    const auto native_hdr = MakeOverlaySourcePlan(true, false, true, false, Format::kBgra8,
                                                  Format::kHdr10, Format::kBgra8);
    Check(native_hdr.reject_legacy && !native_hdr.reject_no_transfer_source &&
              native_hdr.source == OverlaySourceKind::kNone,
          "native HDR rejects the SDR overlay legacy readback");
}

void ToneCurvePairRows() {
    const vis::FrameStamp stamp{vis::Bit(vis::kToneCurve), 10, 12, true};
    Check(!vis::ToneCaptureRequested(false, stamp) && vis::ToneCaptureRequested(true, stamp) &&
              !vis::ToneCaptureRequested(true, {}) &&
              !vis::ToneCaptureRequested(true, {0, 10, 12, true}),
          "tone capture is requested only when enabled for the sampled frame");
    Check(vis::TonePairMatches(stamp, stamp, 10, 12, 3, 3, 3) &&
              !vis::TonePairMatches({}, stamp, 10, 12, 3, 3, 3) &&
              !vis::TonePairMatches(stamp, {stamp.mask, 10, 13, true}, 10, 12, 3, 3, 3) &&
              !vis::TonePairMatches(stamp, stamp, 10, 12, 3, 4, 3) &&
              !vis::TonePairMatches(stamp, stamp, 10, 12, 3, 3, 4) &&
              !vis::TonePairMatches(stamp, stamp, 10, 12, 0, 0, 0),
          "tone snapshots and constants must name the same frame and draw");
    const std::array<uint8_t, 16> input{1, 2, 3, 4, 5, 6, 99, 99, 7, 8, 9, 10, 11, 12, 99, 99};
    const std::array<uint8_t, 16> output{13, 14, 15, 16, 17, 18, 99, 99, 19, 20, 21, 22, 23, 24, 99, 99};
    const std::array<uint8_t, 24> expected{1, 2, 3, 4, 5, 6, 13, 14, 15, 16, 17, 18,
                                           7, 8, 9, 10, 11, 12, 19, 20, 21, 22, 23, 24};
    std::array<uint8_t, 24> result{};
    Check(vis::PackToneCurveRow(input, output, result, 2) && result == expected,
          "tone pair interleaves input and output RGB without the alpha lanes");
    for (int short_part = 0; short_part != 3; ++short_part) {
        result.fill(42);
        const auto in = std::span(input).first(short_part == 0 ? 15 : 16);
        const auto out = std::span(output).first(short_part == 1 ? 15 : 16);
        auto dst = std::span(result).first(short_part == 2 ? 23 : 24);
        Check(!vis::PackToneCurveRow(in, out, dst, 2) &&
                  std::all_of(result.begin(), result.end(), [](uint8_t x) { return x == 42; }),
              "a truncated pair is rejected before any output is written");
    }
    Check(vis::PackToneCurveRow({}, {}, {}, 0), "an empty tone pair row is valid");
}

std::string Read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

void Options() {
    vis::FrameMasks frame_masks;
    const uint32_t wanted = vis::Bit(vis::kDepth) | vis::Bit(vis::kMirror);
    Check(vis::FrameMask(true, 40, 40, 3, wanted) == wanted &&
          vis::FrameMask(false, 40, 40, 3, wanted) == 0 &&
          vis::FrameMask(true, 41, 40, 3, wanted) == 0 &&
          vis::FrameMask(true, 39, 40, 3, wanted) == 0 &&
          vis::FrameMask(true, 40, 40, 0, wanted) == 0 &&
          vis::FrameMask(true, 40, 40, 3, 0) == 0,
          "only selected take frames expose their requested streams");
    Check(frame_masks.Get(0).mask == 0 && !frame_masks.Get(0).tagged, "unstamped frame has no snapshots");
    for (uint64_t frame = 0; frame != 8; ++frame) {
        frame_masks.Put(frame, {vis::FrameMask(true, frame + 40, 40, 3, wanted), 40, frame + 40, true});
        Check(frame_masks.Get(frame).mask == (frame % 3 == 0 ? wanted : 0), "only selected frames have snapshots");
        const auto stamp = frame_masks.Get(frame);
        Check(stamp.tagged && stamp.first == 40 && stamp.update == frame + 40,
              "reopened list keeps its take update even when not selected");
    }
    frame_masks.Put(256, {wanted, 40, 296, true});
    Check(frame_masks.Get(0).mask == 0 && frame_masks.Get(256).mask == wanted && frame_masks.Get(512).mask == 0,
          "ring wrap cannot return another frame's mask");
    frame_masks.Put(257, {});
    Check(frame_masks.Get(1).mask == 0 && !frame_masks.Get(257).tagged, "unselected wrap clears the old mask");
    vis::FrameMasks concurrent_masks;
    std::atomic<bool> mismatch{false};
    std::atomic<bool> observed{false};
    std::atomic<bool> finished{false};
    std::atomic<uint32_t> published{0};
    std::thread writer([&] {
        concurrent_masks.Put(256, {1, 1, 1, true});
        published.store(1);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!observed.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        if (!observed.load()) {
            finished.store(true);
            return;
        }
        for (uint32_t i = 2; i != 100001; ++i) {
            concurrent_masks.Put(uint64_t(i) * 256, {i, 1, i, true});
            published.store(i);
        }
        finished.store(true);
    });
    std::thread reader([&] {
        while (!finished.load()) {
            const uint32_t i = published.load();
            if (!i) continue;
            const auto stamp = concurrent_masks.Get(uint64_t(i) * 256);
            if (stamp.tagged && (stamp.mask != i || stamp.update != i)) mismatch.store(true, std::memory_order_relaxed);
            if (stamp.tagged) observed.store(true);
        }
    });
    writer.join();
    reader.join();
    Check(observed.load() && !mismatch.load(std::memory_order_relaxed),
          "overlapping slot reuse never returns another frame's mask");
    enum class Format { R8G8B8A8_UNORM, R16G16_FLOAT, R16_FLOAT, R32_FLOAT, R16G16B16A16_FLOAT, R32G32B32A32_FLOAT, Other };
    Check(vis::CaptureFormatMatches(vis::kShadowMask, Format::R8G8B8A8_UNORM) &&
          !vis::CaptureFormatMatches(vis::kShadowMask, Format::Other) &&
          vis::CaptureFormatMatches(vis::kShadowCar, Format::R16G16_FLOAT) &&
          !vis::CaptureFormatMatches(vis::kShadowCar, Format::R16_FLOAT) &&
          vis::CaptureFormatMatches(vis::kShadowRtSun, Format::R8G8B8A8_UNORM) &&
          !vis::CaptureFormatMatches(vis::kShadowRtSun, Format::Other) &&
          vis::CaptureFormatMatches(vis::kShadowContact, Format::R16_FLOAT) &&
          vis::CaptureFormatMatches(vis::kShadowContact, Format::R16G16_FLOAT) &&
          !vis::CaptureFormatMatches(vis::kShadowContact, Format::R32_FLOAT) &&
          vis::CaptureFormatMatches(vis::kDepth, Format::R32_FLOAT) &&
          !vis::CaptureFormatMatches(vis::kDepth, Format::R16_FLOAT) &&
          vis::CaptureFormatMatches(vis::kMirror, Format::R16G16B16A16_FLOAT) &&
          !vis::CaptureFormatMatches(vis::kMirror, Format::Other) &&
          vis::CaptureFormatMatches(vis::kLocalShadowHit, Format::R32G32B32A32_FLOAT) &&
          !vis::CaptureFormatMatches(vis::kLocalShadowHit, Format::R16G16B16A16_FLOAT), "capture format gates");
    Check(vis::CaptureChannel(vis::kShadowMask, 3) == 3 && vis::CaptureChannel(vis::kShadowCar, 0) == 2 &&
          vis::CaptureChannel(vis::kShadowRtSun, 0) == 1 && vis::CaptureChannel(vis::kShadowContact, 3) == 0,
          "capture channels");
    Check(vis::CapturePending(vis::Bit(vis::kShadowMask), 0, vis::kShadowMask) &&
          !vis::CapturePending(0, 0, vis::kShadowMask) &&
          !vis::CapturePending(vis::Bit(vis::kShadowMask), vis::Bit(vis::kShadowMask), vis::kShadowMask),
          "only requested uncopied masks are captured");
    Check(vis::ContactSampling(true, true, true) == vis::Sampling::kBilateral &&
          vis::ContactSampling(false, false, true) == vis::Sampling::kDepthAware &&
          vis::ContactSampling(false, true, true) == vis::Sampling::kPoint &&
          vis::ContactSampling(false, false, false) == vis::Sampling::kPoint, "contact sampling");
    Check(vis::TermSampling(vis::kShadowCar) == vis::Sampling::kPoint &&
          vis::TermSampling(vis::kShadowRtSun) == vis::Sampling::kLinear, "shadow input sampling");
    Check(vis::MaskSampling(1, false, false) == vis::Sampling::kAnisotropic &&
          vis::MaskSampling(0, false, false) == vis::Sampling::kPoint &&
          vis::MaskSampling(0, true, true) == vis::Sampling::kLinear &&
          vis::MaskSampling(0, false, true) == vis::Sampling::kMinLinear &&
          vis::MaskSampling(0, true, false) == vis::Sampling::kMagLinear, "native mask sampling");
    Check(vis::MaskProductReadable(true, false, false, true) &&
          !vis::MaskProductReadable(false, false, false, true) &&
          !vis::MaskProductReadable(true, true, false, true) &&
          !vis::MaskProductReadable(true, false, true, true) &&
          !vis::MaskProductReadable(true, false, false, false), "native mask product gate");
    Check(vis::MaskReducedFresh(true, 7, 7) && !vis::MaskReducedFresh(false, 7, 7) &&
          !vis::MaskReducedFresh(true, 6, 7) && vis::MaskSlotMatches(4, 4) &&
          !vis::MaskSlotMatches(4, 5) && vis::MaskChannelValid(3) && !vis::MaskChannelValid(4),
          "native mask bound image and channel");
    Check(vis::SameFrame(5, 5) && !vis::SameFrame(4, 5) &&
          vis::MaskProvenance(true, true) && !vis::MaskProvenance(false, true) &&
          !vis::MaskProvenance(true, false) && vis::RendererAge(10, 7) == 3,
          "mask frame identity and mirror renderer age");
    Check(vis::MirrorProducedFrame({0, 40, 42, true}, 40, 45, 3) == 2 &&
          vis::MirrorProducedFrame({0, 40, 45, true}, 40, 45, 3) == 5 &&
          vis::MirrorProducedFrame({0, 39, 42, true}, 40, 45, 3) == INT64_MIN &&
          vis::MirrorProducedFrame({0, 40, 46, true}, 40, 45, 3) == INT64_MIN &&
          vis::MirrorProducedFrame({}, 40, 45, 0) == 5 &&
          vis::MirrorProducedFrame({}, 40, 45, 1) == INT64_MIN,
          "mirror origin uses the take's update counter or is unknown");
    Check(vis::TermAbsence(false, false) == vis::Absence::kOff &&
          vis::TermAbsence(true, false) == vis::Absence::kNotUsed &&
          vis::TermAbsence(true, true) == vis::Absence::kUnavailable, "absence reasons");
    vis::Frame mirror{};
    uint64_t samples = 1;
    mirror.planes[vis::kMirror].pixel_bytes = 8;
    vis::VerifyMirrorOverlay(mirror, &samples);
    Check(mirror.planes[vis::kMirror].pixel_bytes == 8 && mirror.absent[vis::kMirror] == vis::Absence::kNone,
          "one contributing glass sample confirms the snapshot");
    samples = 0;
    vis::VerifyMirrorOverlay(mirror, &samples);
    Check(!mirror.planes[vis::kMirror].pixel_bytes && mirror.absent[vis::kMirror] == vis::Absence::kNotUsed,
          "a submitted glass draw with no contributing samples is unread");
    mirror = {};
    samples = 1;
    vis::VerifyMirrorOverlay(mirror, &samples);
    Check(mirror.absent[vis::kMirror] == vis::Absence::kUnavailable, "a contributing glass draw without a snapshot is unavailable");
    mirror = {};
    mirror.planes[vis::kMirror].pixel_bytes = 8;
    vis::VerifyMirrorOverlay(mirror, nullptr);
    Check(!mirror.planes[vis::kMirror].pixel_bytes && mirror.absent[vis::kMirror] == vis::Absence::kUnavailable,
          "failed coverage cannot confirm the snapshot");
    samples = 0;
    int reads = 0;
    const auto read_zero = [&] { ++reads; return &samples; };
    mirror = {};
    mirror.planes[vis::kMirror].pixel_bytes = 8;
    vis::ReadMirrorOverlay(mirror, false, read_zero);
    Check(reads == 0 && !mirror.planes[vis::kMirror].pixel_bytes && mirror.absent[vis::kMirror] == vis::Absence::kUnavailable,
          "an unfinished or discarded frame cannot turn an unread query into a measured zero");
    mirror = {};
    mirror.planes[vis::kMirror].pixel_bytes = 8;
    vis::ReadMirrorOverlay(mirror, true, read_zero);
    Check(reads == 1 && !mirror.planes[vis::kMirror].pixel_bytes && mirror.absent[vis::kMirror] == vis::Absence::kNotUsed,
          "the completed frame measures zero coverage");
    samples = 1;
    mirror = {};
    mirror.planes[vis::kMirror].pixel_bytes = 8;
    vis::ReadMirrorOverlay(mirror, true, read_zero);
    Check(reads == 2 && mirror.planes[vis::kMirror].pixel_bytes == 8 && mirror.absent[vis::kMirror] == vis::Absence::kNone,
          "a completed positive measurement retains the snapshot");
    Check(vis::MaskAbsence(false) == vis::Absence::kNotUsed &&
          vis::MaskAbsence(true) == vis::Absence::kUnavailable, "unread mask versus unreadable mask");
    Check(vis::ContactAbsence(false, false, true) == vis::Absence::kOff &&
          vis::ContactAbsence(true, true, false) == vis::Absence::kOff &&
          vis::ContactAbsence(true, false, false) == vis::Absence::kNotUsed &&
          vis::ContactAbsence(true, false, true) == vis::Absence::kUnavailable, "gated contact is off");
    const auto mirror_crop = vis::StreamCrop(vis::kMirror, {8, 16, 12, 20}, 128, 72, 64, 20);
    const auto screen_crop = vis::StreamCrop(vis::kDepth, {8, 16, 12, 20}, 128, 72, 64, 36);
    Check(mirror_crop.x == 0 && mirror_crop.y == 0 && mirror_crop.width == 64 && mirror_crop.height == 20 &&
          screen_crop.x == 4 && screen_crop.y == 8 && screen_crop.width == 6 && screen_crop.height == 10,
          "a screen region crops screen depth and preserves the whole mirror");
    Check(vis::DepthTagMask(false, 8) == 7 && vis::DepthTagMask(true, 8) == 15, "depth tag mask");
    Check(vis::DepthGridFor(true, true) == vis::DepthGrid::kFull &&
          vis::DepthGridFor(false, true) == vis::DepthGrid::kRotating &&
          vis::DepthGridFor(false, false) == vis::DepthGrid::kReduced, "depth grid choice");
    Check(vis::ProducedFrame(vis::kMirror, true, 3, 0) == 3 &&
          vis::ProducedFrame(vis::kMirror, true, 3, 1) == INT64_MIN &&
          vis::ProducedFrame(vis::kShadowMask, false, 3, 0) == INT64_MIN &&
          vis::ProducedFrame(vis::kShadowContact, true, 3, 1) == 2, "source age units");
    Check(vis::IsNativeShadowMask(true, vis::kMaskPage, vis::kMaskFormat, vis::kMaskMinWidth) &&
          !vis::IsNativeShadowMask(false, vis::kMaskPage, vis::kMaskFormat, vis::kMaskMinWidth) &&
          !vis::IsNativeShadowMask(true, vis::kMaskPage + 1, vis::kMaskFormat, vis::kMaskMinWidth) &&
          !vis::IsNativeShadowMask(true, vis::kMaskPage, vis::kMaskFormat + 1, vis::kMaskMinWidth) &&
          !vis::IsNativeShadowMask(true, vis::kMaskPage, vis::kMaskFormat, vis::kMaskMinWidth - 1), "mask identity");
    uint32_t mask = 0;
    Check(vis::ParseBuffers("", mask) && !mask, "default disabled");
    Check(vis::ParseBuffers("off", mask) && !mask, "explicit off");
    Check(vis::ParseBuffers("all", mask) && mask == (1u << vis::kCount) - 1, "all streams");
    Check(vis::ParseBuffers("reflhit", mask) && mask == vis::Bit(vis::kReflHit), "hit stream alone");
    Check(vis::ParseBuffers("roadrefl", mask) && mask == vis::Bit(vis::kRoadRefl), "road reflection stream alone");
    Check(vis::ParseBuffers("vol,shafts", mask) && mask == vis::kAtmosphereMask, "atmosphere streams alone");
    Check(vis::ParseBuffers("shadow_mask,shadow_car,shadow_rt_sun,shadow_contact,depth,mirror", mask) &&
          mask == (vis::Bit(vis::kShadowMask) | vis::Bit(vis::kShadowCar) | vis::Bit(vis::kShadowRtSun) |
                   vis::Bit(vis::kShadowContact) | vis::Bit(vis::kDepth) | vis::Bit(vis::kMirror)), "new streams are individually selectable");
    struct ExpectedStream { vis::Buffer id; const char* name; const char* encoding; const char* space; uint32_t channels, bytes; };
    const ExpectedStream expected[] = {
        {vis::kShadowMask, "shadow_mask", "f32le", "visibility", 1, 4},
        {vis::kShadowCar, "shadow_car", "f16le", "visibility", 1, 2},
        {vis::kShadowRtSun, "shadow_rt_sun", "u8", "visibility", 1, 1},
        {vis::kShadowContact, "shadow_contact", "f16le", "visibility", 1, 2},
        {vis::kDepth, "depth", "f32le", "view-depth-metres", 1, 4},
        {vis::kMirror, "mirror", "f16le", "linear-scene", 3, 2},
        {vis::kLocalShadowHit, "local_shadow_hit", "f32le", "local-shadow-metres", 4, 4},
        {vis::kToneCurve, "tone_curve", "f16le", "linear-rec709-tone-curve-pair", 6, 2},
    };
    for (const auto& e : expected) {
        const auto& s = vis::kStreams[e.id];
        Check(std::string_view(s.name) == e.name && std::string_view(s.encoding) == e.encoding &&
              std::string_view(s.space) == e.space && s.channels == e.channels && s.channel_bytes == e.bytes,
              "capture stream format");
        Check(vis::ParseBuffers(e.name, mask) && mask == vis::Bit(e.id), "capture stream available by name");
    }
    Check(vis::ParseBuffers("class,hdr", mask) && mask == (vis::Bit(vis::kClass) | vis::Bit(vis::kHdr)), "named subset");
    for (auto bad : {"motion,motion", "final,", ",class", "unknown"}) {
        Check(!vis::ParseBuffers(bad, mask), "invalid list");
    }
    for (uint64_t i = 0; i < 12; ++i) Check(vis::Selected(i, 3, 4) == (i == 3 || i == 7 || i == 11), "take-relative cadence");
    Check(!vis::Selected(3, 3, 0), "zero cadence guard");
    capture::LumaCrop crop;
    Check(vis::ParseRects("5,3,10,12;1,10,5,14", crop) &&
          crop.x == 1 && crop.y == 3 && crop.width == 14 && crop.height == 21, "rectangle union bounds");
    Check(!vis::ParseRects("1,2,3,4;", crop) && !vis::ParseRects("4294967295,0,1,1", crop), "invalid rectangles");
    crop = vis::ScaleCrop({1, 3, 4, 2}, 10, 10, 5, 5);
    Check(crop.x == 0 && crop.y == 1 && crop.width == 3 && crop.height == 2, "scale uses outward rounding");
    Check(!vis::ScaleCrop({1, 2, 4, 9}, 10, 10, 5, 5).width, "outside crop fails");
    crop = vis::ScaleCrop({}, 1280, 720, 640, 360);
    Check(crop.width == 640 && crop.height == 360, "native full-frame size");
}

void Classes() {
    constexpr std::array<uint8_t, 16> world{255, 255, 1, 1, 255, 255, 255, 6, 2, 255, 255, 255, 255, 255, 5, 255};
    constexpr std::array<uint8_t, 16> vehicle{255, 255, 1, 1, 255, 255, 255, 6, 2, 2, 2, 3, 255, 255, 4, 255};
    for (uint32_t material = 0; material < 256; ++material) {
        const auto& lut = (material & 128) ? vehicle : world;
        const uint32_t cls = material % 32;
        const uint32_t expected = cls < lut.size() ? lut[cls] : 255;
        Check(VisualClass(material, false, false) == expected, "material classification");
        Check(VisualClass(material, true, false) == (cls == 0 ? 0 : expected), "sky only for clear material");
        Check(VisualClass(material, true, true) == 7, "UI overrides scene class");
    }
}

void ReflectionIds() {
    constexpr std::array<uint, 16> screen{6, 6, 3, 3, 6, 6, 6, 6, 1, 6, 6, 6, 6, 5, 2, 6};
    for (uint cls = 0; cls < screen.size(); ++cls) {
        Check(ReflHitScreen(cls, 0, false) == screen[cls], "SSR hit uses the hit material");
        Check(ReflHitScreen(cls, GB_FLAG_VEHICLE, false) == 1, "material vehicle wins");
        Check(ReflHitScreen(cls, 0, true) == 1, "depth vehicle wins");
        Check(ReflHitCity(cls) == 16 + cls, "city class is preserved");
    }
    Check(ReflHitCity(255) == 16 && kReflHitSsrSky == 4, "unknown city material and SSR sky");
    Check(ReflHitFallback(GB_CLASS_ROAD, 0, true) == 7 && ReflHitFallback(GB_CLASS_WET_ROAD, 0, true) == 7, "native road view");
    Check(ReflHitFallback(GB_CLASS_ROAD, GB_FLAG_SSR, false) == 0, "road without a current planar view");
    Check(ReflHitFallback(GB_CLASS_ROAD, GB_FLAG_VEHICLE, true) == 0, "vehicle receiver excluded");
    Check(ReflHitFallback(GB_CLASS_GLASS, GB_FLAG_SSR, true) == 7 && ReflHitFallback(GB_CLASS_WATER, GB_FLAG_SSR, true) == 7, "native glass and water planar source");
    Check(ReflHitFallback(GB_CLASS_GLASS, GB_FLAG_SSR, false) == 8 && ReflHitFallback(GB_CLASS_METAL, GB_FLAG_SSR, true) == 8, "environment fallback");
    Check(ReflHitFallback(GB_CLASS_METAL, 0, false) == 0, "matte non-receiver");
    Check(ReflHitDominant(1, .25f, 17, .25f, 7) == 7, "native fallback has most weight");
    Check(ReflHitDominant(1, .40f, 17, .30f, 7) == 1, "SSR has most weight");
    Check(ReflHitDominant(1, .20f, 17, .49f, 7) == 17, "RT has most weight");
    Check(ReflHitDominant(1, .50f, 17, .50f, 7) == 1, "SSR wins the tie");
    Check(ReflHitDominant(1, .10f, 17, 0.f, 0) == 1, "no native fallback");
    Check(ReflHitDominant(0, 0.f, kReflHitRtMiss, 0.f, 7) == 7, "unshaded miss preserves the native result");
    Check(ReflHitDominant(0, 0.f, kReflHitRtCar, 0.f, 0) == 0, "unshaded car is absent from the visible lane");
    Check(ReflHitHandoffDominant(1, .30f, .40f, 35, .10f, 7) == 36, "validated reuse can win against RT and the native rung");
    Check(ReflHitHandoffDominant(1, .30f, .32f, 35, .36f, 7) == 35, "shaded cars can be attributed to RT");
    const auto handoff = ReflHitPackHandoff(36, 35, 1, 8, .6f);
    Check((handoff & 0xffffu) == 0x2324u && ReflHitFallbackId(handoff) == 8 &&
          ReflHitScreenId(handoff) == 1 && ReflHitScreenFraction(handoff) == 4.0f / 7.0f, "visible and query IDs retain their on-disk lanes");
    const auto packed = ReflHitPack(1, kReflHitRtCar, 5, 7);
    Check(packed == 0x07052001u && ReflHitScreenId(packed) == 5 && ReflHitFallbackId(packed) == 7,
          "visible and query bytes precede the scratch bytes");
    Check(ReflHitPack(7, kReflHitRtMiss, 0, 7) == 0x07002107u && kReflHitRtUnresolved == 34 && kReflHitRtCarShaded == 35 && kReflHitReuse == 36, "RT query codes");
    for (uint confidence = 0; confidence <= 63; ++confidence) {
        const uint with_confidence = ReflHitPackHandoff(1, kReflHitRtCar, 5, 7, 1.0f) | ReflHitPackConfidence(confidence);
        Check((with_confidence & 0xffffu) == (packed & 0xffffu) && ReflHitScreenId(with_confidence) == 5 &&
              ReflHitFallbackId(with_confidence) == 7 && ReflHitScreenFraction(with_confidence) == 1.0f,
              "confidence preserves the hit IDs and screen fraction");
        const uint updated = ReflHitPackHandoff(18, 18, 5, 7, ReflHitScreenFraction(with_confidence)) |
                              ReflHitConfidenceBits(with_confidence);
        Check(ReflHitConfidence(updated) == confidence && (updated & 0xffffu) == 0x1212u,
              "RT outcomes preserve screen confidence");
    }
    Check(RoadReflectionLobe(-0.125f, 0.5f, 0.5f, 1.0f) == 0.125f, "subtract the signed replacement from the native lobe");
    Check(RoadReflectionLobe(0.125f, 8.0f, 0.5f, 1.0f) == 0.625f, "combine the correction and capped planar radiance");
    Check(RoadReflectionLobe(-0.25f, 0.5f, 0.25f, 1.0f) == 0.0f, "combined radiance cannot be negative");
    Check(RoadReflectionLobe(0.5f, 0.0f, 1.0f, 1.0f) == 0.5f, "missing planar view leaves the traced lobe");
}

void Writers(const fs::path& take) {
    vis::Writer writer;
    writer.Reset(take);
    vis::Frame frame{};
    uint64_t end = 0;
    for (size_t i = 0; i < vis::kToneCurve; ++i) {
        frame.planes[i] = vis::Place({2, 1, 2, 2}, 8, 4, vis::kStreams[i].max_source_bytes,
                                    (i == vis::kGi || i == vis::kShadowCar) ? 2 : i == vis::kShadowRtSun ? 1 : 0,
                                    i == vis::kFinal, end);
        if (i >= vis::kShadowMask && i <= vis::kShadowContact) {
            frame.planes[i].sampling = i == vis::kShadowCar ? vis::Sampling::kPoint : vis::Sampling::kLinear;
            frame.planes[i].frame_width = 16;
            frame.planes[i].frame_height = 8;
        }
        if (i == vis::kDepth) {
            frame.planes[i].frame_width = 16;
            frame.planes[i].frame_height = 8;
            frame.planes[i].render_width = 16;
            frame.planes[i].render_height = 8;
            frame.planes[i].depth_grid = vis::DepthGrid::kRotating;
            frame.planes[i].depth_phase = 1;
            frame.planes[i].produced_frame = 0;
        }
        if (i == vis::kMirror) {
            frame.planes[i].produced_frame = 0;
            frame.planes[i].frame_width = 16;
            frame.planes[i].frame_height = 8;
        }
    }
    Check(frame.planes[vis::kHdr].offset == 512 && frame.planes[vis::kLocalShadowHit].offset == 8704 &&
          end == 9216, "D3D12 placement alignment");
    uint64_t odd_end = 1;
    const auto odd = vis::Place({0, 0, 257, 1}, 257, 1, 1, 0, false, odd_end);
    Check(odd.offset == 512 && odd.row_pitch == 512 && odd_end == 1024, "unaligned footprint");
    std::vector<uint8_t> bytes(end, 0xee);
    for (const auto& plane : frame.planes) {
        if (!plane.crop.width) continue;
        for (uint32_t y = 0; y < 2; ++y) {
            for (uint32_t x = 0; x < 2; ++x) {
                auto* pixel = bytes.data() + plane.offset + size_t(y) * plane.row_pitch + x * plane.pixel_bytes;
                for (uint32_t n = 0; n < plane.pixel_bytes; ++n) pixel[n] = uint8_t(1 + y * 32 + x * 8 + n);
            }
        }
    }
    std::string why;
    const auto& hit_plane = frame.planes[vis::kReflHit];
    const std::array hit_words{ReflHitPack(1, 32, 1, 7), ReflHitPack(7, 33, 0, 7), ReflHitPack(18, 18, 6, 7), ReflHitPack(8, 0, 0, 8)};
    for (size_t i = 0; i < hit_words.size(); ++i) {
        const size_t offset = hit_plane.offset + i / 2 * hit_plane.row_pitch + i % 2 * sizeof(uint32_t);
        for (size_t b = 0; b < sizeof(uint32_t); ++b) bytes[offset + b] = uint8_t(hit_words[i] >> (8 * b));
    }
    const auto& mask_plane = frame.planes[vis::kShadowMask];
    const auto& depth_plane = frame.planes[vis::kDepth];
    const uint8_t masks[] = {0, 64, 128, 255};
    for (size_t i = 0; i < 4; ++i) {
        bytes[mask_plane.offset + i / 2 * mask_plane.row_pitch + i % 2 * mask_plane.pixel_bytes] = masks[i];
        const uint32_t tagged_depth = 0x41200007u;  // 10 metres with all depth tags set
        std::memcpy(bytes.data() + depth_plane.offset + i / 2 * depth_plane.row_pitch + i % 2 * depth_plane.pixel_bytes,
                    &tagged_depth, sizeof(tagged_depth));
    }
    Check(writer.Write(frame, bytes, why), "write every visual stream");
    frame.index = 4;
    frame.planes[vis::kDepth].depth_phase = 3;
    frame.planes[vis::kDepth].produced_frame = 4;
    frame.planes[vis::kFinal].swap_rb = false;
    frame.planes[vis::kRefl] = {};
    frame.planes[vis::kShafts] = {};
    frame.empty = vis::Bit(vis::kShafts);
    Check(writer.Write(frame, bytes, why) && writer.Finish(why), "publish sparse metadata");
    const auto root = take / "buffers";
    Check(Read(root / "final/frame_0.bin") == std::string("\3\2\1\13\12\11\43\42\41\53\52\51", 12), "BGRA to RGB, row padding stripped");
    Check(Read(root / "final/meta.json").contains("\"source_grid\":{\"source_w\":8,\"source_h\":4,\"x\":2,\"y\":1}"), "final records its source crop");
    Check(Read(root / "final/frame_4.bin") == std::string("\1\2\3\11\12\13\41\42\43\51\52\53", 12), "RGBA to RGB");
    Check(Read(root / "hdr/frame_0.bin").substr(0, 12) == std::string("\1\2\3\4\5\6\11\12\13\14\15\16", 12), "HDR half byte order and channels");
    Check(Read(root / "ao/frame_0.bin") == std::string("\1\2\11\12\41\42\51\52", 8), "AO first half channel");
    Check(Read(root / "gi/frame_0.bin").substr(0, 6) == std::string("\3\4\5\6\7\10", 6), "GI extracts yzw");
    const auto shadow_mask = Read(root / "shadow_mask/frame_0.bin");
    float mask_values[4]{};
    if (shadow_mask.size() == sizeof(mask_values)) std::memcpy(mask_values, shadow_mask.data(), sizeof(mask_values));
    Check(shadow_mask.size() == sizeof(mask_values) && mask_values[0] == 0.0f &&
          std::abs(mask_values[1] - 128.0f / 255.0f) < 1e-6f && mask_values[2] == 1.0f && mask_values[3] == 1.0f &&
          Read(root / "shadow_mask/meta.json").contains("\"transform\":\"clamp(stored * 2, 0, 1)\""), "native shadow mask is normalized");
    Check(Read(root / "shadow_mask/meta.json").contains("\"sampling\":{\"filter\":\"linear\",\"frame_w\":16,\"frame_h\":8,\"source_w\":8,\"source_h\":4,\"x\":2,\"y\":1,\"scale_x\":[8,16],\"scale_y\":[4,8]}") &&
          Read(root / "shadow_car/meta.json").contains("\"filter\":\"point\""), "native-size shadow publishes filter and scale");
    const auto depth = Read(root / "depth/frame_0.bin");
    float depth_value = 0;
    if (depth.size() >= sizeof(depth_value)) std::memcpy(&depth_value, depth.data(), sizeof(depth_value));
    Check(depth.size() == 16 && depth_value == 10.0f && Read(root / "depth/meta.json").contains("\"transform\":\"strip-depth-tags\""), "depth strips the tags and writes metres");
    Check(Read(root / "depth/meta.json").contains("\"rule\":\"rotating-2x2\",\"frame_w\":16,\"frame_h\":8,\"render_w\":16,\"render_h\":8,\"block\":2,\"source_w\":8,\"source_h\":4,\"x\":2,\"y\":1") &&
          Read(root / "depth/meta.json").contains("\"frame\":0,\"produced_frame\":0,\"phase\":1") &&
          Read(root / "depth/meta.json").contains("\"frame\":4,\"produced_frame\":4,\"phase\":3"), "depth records its grid and per-frame phase");
    Check(Read(root / "mirror/meta.json").contains("\"source_grid\":{\"source_w\":8,\"source_h\":4,\"x\":2,\"y\":1,\"frame_w\":16,\"frame_h\":8,\"mapping\":\"independent-target\"}"), "mirror records its source crop");
    Check(Read(root / "mirror/meta.json").contains("\"frame\":4,\"produced_frame\":0,\"age_updates\":4"),
          "mirror age and produced frame use take updates");
    Check(Read(root / "shadow_car/frame_0.bin") == std::string("\3\4\13\14\43\44\53\54", 8) &&
          Read(root / "shadow_rt_sun/frame_0.bin") == std::string("\2\12\42\52", 4) &&
          Read(root / "shadow_contact/frame_0.bin").size() == 8 && Read(root / "mirror/frame_0.bin").size() == 24,
          "car, RT sun, contact and mirror formats extract their channels");
    Check(Read(root / "class/frame_0.bin") == std::string("\1\11\41\51", 4), "packed class bytes");
    const auto local_shadow = Read(root / "local_shadow_hit/frame_0.bin");
    Check(local_shadow.size() == 64 && local_shadow[15] == 16 && local_shadow[32] == 33 && local_shadow[63] == 56,
          "local shadow preserves four full float32 channels without row padding");
    Check(Read(root / "local_shadow_hit/meta.json").contains(
              "\"channel_names\":[\"blocker_metres\",\"emitter_metres\",\"radius_metres\",\"eligible\"]"),
          "local shadow names its distance and eligibility lanes");
    Check(Read(root / "motion/frame_0.bin").substr(0, 8) == std::string("\1\2\3\4\11\12\13\14", 8), "packed two-channel motion");
    Check(Read(root / "roadrefl/frame_0.bin").size() == 16 &&
          Read(root / "roadrefl/meta.json").contains("\"domain\":\"road-reflection-lobe-v1\",\"channel_names\":[\"combined_luma\",\"screen_confidence\"],\"source_w\":8,\"source_h\":4,\"x\":2,\"y\":1"),
          "combined road reflection stores both half-float lanes and its exact layout");
    Check(Read(root / "motion/meta.json") == "{\"w\":2,\"h\":2,\"channels\":2,\"encoding\":\"f16le\",\"space\":\"motion-px\",\"frames\":[0,4]}\n", "exact motion metadata");
    Check(Read(root / "vol/frame_0.bin").size() == 24 &&
          Read(root / "vol/meta.json").contains("\"frames\":[0,4],\"domain\":\"atmosphere-light-v1\""), "volume stores linear RGB");
    Check(Read(root / "shafts/meta.json").contains("\"empty_frames\":[4]") &&
          !fs::exists(root / "shafts/frame_4.bin"), "gated frame is indexed without a pixel payload");
    Check(Read(root / "refl/meta.json") == "{\"w\":2,\"h\":2,\"channels\":3,\"encoding\":\"f16le\",\"space\":\"linear-scene\",\"frames\":[0],\"source\":\"ssr-resolve-input\"}\n" &&
          !fs::exists(root / "refl/frame_4.bin"), "missing frame stays absent");
    Check(Read(root / "reflhit/frame_4.bin") == std::string("\1\40\7\41\22\22\10\0", 8), "hit IDs without scratch bytes or padding");
    const auto hit_meta = Read(root / "reflhit/meta.json");
    Check(hit_meta.starts_with("{\"w\":2,\"h\":2,\"channels\":2,\"encoding\":\"u8\",\"space\":\"class-id\",\"frames\":[0,4],") &&
          hit_meta.contains("\"domain\":\"reflection-hit-v1\",\"source\":\"surface-trace\"") &&
          hit_meta.contains("\"x\":2,\"y\":1,\"channel_names\":[\"visible\",\"rt_query\"]") &&
          hit_meta.contains("\"32\":\"rt_car\",\"33\":\"rt_miss\""), "hit stream metadata");
    Check(!writer.Write(frame, bytes, why), "duplicate frame index refused");
    frame.index++;
    frame.planes[vis::kFinal].alternate = true;
    Check(!writer.Write(frame, bytes, why), "changing the signal source is refused");
    frame.planes[vis::kFinal].alternate = false;
    frame.planes[vis::kFinal].crop.x++;
    Check(!writer.Write(frame, bytes, why), "moving crop refused");
    writer.Reset(take / "truncated");
    Check(!writer.Write(frame, std::span(bytes).first(255), why), "truncated readback refused");
    writer.Reset(take / "native");
    vis::Frame native;
    native.planes[vis::kReflHit] = hit_plane;
    native.planes[vis::kReflHit].alternate = true;
    Check(writer.Write(native, bytes, why) && writer.Finish(why) &&
          Read(take / "native/buffers/reflhit/meta.json").contains("\"source\":\"native-material\""), "native source is tagged");
    writer.Reset(take / "empty");
    Check(writer.Write({}, {}, why) && writer.Finish(why) && !fs::exists(take / "empty"), "absent streams produce no files");
    vis::Frame gated{};
    gated.empty = vis::kAtmosphereMask;
    Check(writer.Write(gated, {}, why) && !writer.Write(gated, {}, why), "gated frame is written once");
    Check(writer.Finish(why) && Read(take / "empty/buffers/shafts/meta.json").contains(
          "{\"w\":0,\"h\":0,\"channels\":3,\"encoding\":\"f16le\",\"space\":\"linear-scene\",\"frames\":[]"), "all-gated stream has metadata");
    writer.Reset(take / "provenance");
    vis::Frame origin{};
    origin.index = 3;
    origin.planes[vis::kShadowContact] = frame.planes[vis::kShadowContact];
    origin.planes[vis::kShadowContact].produced_frame = -2;
    origin.planes[vis::kShadowContact].stage = vis::Stage::kHistory;
    Check(writer.Write(origin, bytes, why), "write a frame with its source frame and stage");
    origin.index = 4;
    origin.planes[vis::kShadowContact] = {};
    origin.absent[vis::kShadowContact] = vis::Absence::kOff;
    Check(writer.Write(origin, {}, why) && !writer.Write(origin, {}, why), "missing frame is indexed once");
    Check(writer.Finish(why) &&
          Read(take / "provenance/buffers/shadow_contact/meta.json").contains("\"absent\":[{\"frame\":4,\"reason\":\"off\"}]") &&
          Read(take / "provenance/buffers/shadow_contact/meta.json").contains("\"origins\":[{\"frame\":3,\"produced_frame\":-2,\"stage\":\"history\"}]") &&
          !fs::exists(take / "provenance/buffers/shadow_contact/frame_4.bin"), "publish source provenance and absence reason");
    writer.Reset(take / "future");
    origin.planes[vis::kShadowContact] = frame.planes[vis::kShadowContact];
    origin.planes[vis::kShadowContact].produced_frame = 5;
    origin.absent[vis::kShadowContact] = vis::Absence::kNone;
    Check(!writer.Write(origin, bytes, why), "a source frame cannot be in the future");

    writer.Reset(take / "cabin-depth");
    vis::Frame cabin{};
    cabin.planes[vis::kDepth] = frame.planes[vis::kDepth];
    cabin.planes[vis::kDepth].produced_frame = 0;
    cabin.planes[vis::kDepth].depth_tag_mask = 15;
    const uint32_t cabin_tagged_depth = 0x4120000fu;
    std::memcpy(bytes.data() + cabin.planes[vis::kDepth].offset, &cabin_tagged_depth, sizeof(cabin_tagged_depth));
    const bool wrote_cabin = writer.Write(cabin, bytes, why) && writer.Finish(why);
    const auto cabin_depth = Read(take / "cabin-depth/buffers/depth/frame_0.bin");
    float cabin_value = 0;
    if (cabin_depth.size() >= sizeof(cabin_value)) std::memcpy(&cabin_value, cabin_depth.data(), sizeof(cabin_value));
    Check(wrote_cabin && cabin_value == 10.0f, "depth strips the cabin tag when that tag is in use");

    writer.Reset(take / "retry");
    vis::Frame retry{};
    retry.planes[vis::kFinal] = frame.planes[vis::kFinal];
    retry.planes[vis::kShadowMask] = frame.planes[vis::kShadowMask];
    retry.planes[vis::kShadowMask].sampling = vis::Sampling::kUnspecified;
    Check(!writer.Write(retry, bytes, why), "missing shadow sampling is refused");
    Check(!std::filesystem::exists(take / "retry/buffers/final/frame_0.bin"), "failed frame rolls back earlier streams");
    Check(!fs::exists(take / "retry/buffers"), "failed frame removes its newly created folders");
    retry.planes[vis::kShadowMask].sampling = vis::Sampling::kLinear;
    Check(writer.Write(retry, bytes, why) && writer.Finish(why), "retry after a refused frame succeeds without cleanup");

    const auto existing = take / "existing/buffers/final";
    fs::create_directories(existing);
    { std::ofstream keep(existing / "keep.txt"); keep << "unchanged"; }
    writer.Reset(take / "existing");
    retry.planes[vis::kShadowMask].sampling = vis::Sampling::kUnspecified;
    Check(!writer.Write(retry, bytes, why) && Read(existing / "keep.txt") == "unchanged" &&
          !fs::exists(existing / "frame_0.bin"), "rollback preserves pre-existing folders and files");
    { std::ofstream keep(existing / "frame_0.bin"); keep << "previous"; }
    retry.planes[vis::kShadowMask].sampling = vis::Sampling::kLinear;
    Check(!writer.Write(retry, bytes, why) && Read(existing / "frame_0.bin") == "previous",
          "a pre-existing frame is not overwritten");

    writer.Reset(take / "invalid-shadow");
    vis::Frame bad{};
    bad.planes[vis::kShadowMask] = frame.planes[vis::kShadowMask];
    bad.planes[vis::kShadowMask].frame_width = 0;
    Check(!writer.Write(bad, bytes, why), "shadow frame width must be known");
    bad.planes[vis::kShadowMask].frame_width = 16;
    bad.planes[vis::kShadowMask].frame_height = 0;
    Check(!writer.Write(bad, bytes, why), "shadow frame height must be known");
    bad.planes[vis::kShadowMask].frame_height = 8;
    bad.planes[vis::kShadowMask].stage = static_cast<vis::Stage>(255);
    Check(!writer.Write(bad, bytes, why), "invalid stage is refused");
    bad.planes[vis::kShadowMask].stage = vis::Stage::kUnspecified;
    bad.absent[vis::kShadowMask] = vis::Absence::kOff;
    Check(!writer.Write(bad, bytes, why), "present and absent cannot describe the same frame");
    bad.absent[vis::kShadowMask] = vis::Absence::kNone;
    Check(writer.Write(bad, bytes, why), "valid shadow after refused inputs");
    bad.index = 1;
    bad.planes[vis::kShadowMask].sampling = vis::Sampling::kPoint;
    Check(!writer.Write(bad, bytes, why), "sampling cannot change during a take");
    bad.planes[vis::kShadowMask].sampling = vis::Sampling::kLinear;
    ++bad.planes[vis::kShadowMask].frame_width;
    Check(!writer.Write(bad, bytes, why), "frame scale cannot change during a take");

    writer.Reset(take / "invalid-depth");
    vis::Frame bad_depth{};
    bad_depth.planes[vis::kDepth] = frame.planes[vis::kDepth];
    bad_depth.planes[vis::kDepth].produced_frame = 0;
    bad_depth.planes[vis::kDepth].render_width = 0;
    Check(!writer.Write(bad_depth, bytes, why), "depth render width must be known");
    bad_depth.planes[vis::kDepth].render_width = 16;
    bad_depth.planes[vis::kDepth].render_height = 0;
    Check(!writer.Write(bad_depth, bytes, why), "depth render height must be known");
    bad_depth.planes[vis::kDepth].render_height = 8;
    bad_depth.planes[vis::kDepth].depth_grid = static_cast<vis::DepthGrid>(255);
    Check(!writer.Write(bad_depth, bytes, why), "unknown depth grid is refused");
    bad_depth.planes[vis::kDepth].depth_grid = vis::DepthGrid::kRotating;
    bad_depth.planes[vis::kDepth].depth_phase = 4;
    Check(!writer.Write(bad_depth, bytes, why), "rotating phase outside the four samples is refused");
    bad_depth.planes[vis::kDepth].depth_phase = 2;
    Check(writer.Write(bad_depth, bytes, why), "depth retry accepts a valid phase");
    bad_depth.index = 1;
    bad_depth.planes[vis::kDepth].depth_grid = vis::DepthGrid::kReduced;
    Check(!writer.Write(bad_depth, bytes, why), "depth grid cannot change during a take");
    bad_depth.planes[vis::kDepth].depth_grid = vis::DepthGrid::kRotating;
    ++bad_depth.planes[vis::kDepth].render_width;
    Check(!writer.Write(bad_depth, bytes, why), "depth render size cannot change during a take");
    bad_depth.planes[vis::kDepth].render_width = 16;
    Check(writer.Write(bad_depth, bytes, why) && writer.Finish(why), "depth retry accepts the original grid");

    writer.Reset(take / "invalid-mirror");
    vis::Frame bad_mirror{};
    bad_mirror.planes[vis::kMirror] = frame.planes[vis::kMirror];
    bad_mirror.planes[vis::kMirror].frame_width = 0;
    Check(!writer.Write(bad_mirror, bytes, why), "mirror frame width must be known");
    bad_mirror.planes[vis::kMirror].frame_width = 16;
    bad_mirror.planes[vis::kMirror].frame_height = 0;
    Check(!writer.Write(bad_mirror, bytes, why), "mirror frame height must be known");

    vis::Frame pause{};
    pause.planes[vis::kAo].crop.width = 1;
    pause.absent[vis::kShadowRtSun] = vis::Absence::kNotUsed;
    pause.empty = vis::Bit(vis::kVol);
    const auto mask = vis::Bit(vis::kFinal) | vis::Bit(vis::kGi) | vis::Bit(vis::kAo) |
                      vis::Bit(vis::kShadowRtSun) | vis::Bit(vis::kVol);
    vis::RecordUnavailable(pause, vis::FrameMask(true, 1, 0, 2, mask));
    Check(pause.absent[vis::kGi] == vis::Absence::kNone, "a skipped sampling update gains no absence");
    vis::RecordUnavailable(pause, vis::FrameMask(true, 2, 0, 2, mask));
    Check(pause.absent[vis::kGi] == vis::Absence::kUnavailable &&
          pause.absent[vis::kFinal] == vis::Absence::kNone &&
          pause.absent[vis::kAo] == vis::Absence::kNone &&
          pause.absent[vis::kRefl] == vis::Absence::kNone &&
          pause.absent[vis::kVol] == vis::Absence::kNone &&
          pause.absent[vis::kShadowRtSun] == vis::Absence::kNotUsed,
          "only missing requested auxiliary samples gain an unavailable record");
}

void ToneCurveWriter(const fs::path& take) {
    vis::Writer writer;
    writer.Reset(take);
    uint64_t end = 0;
    vis::Frame frame{};
    auto& input = frame.planes[vis::kToneCurve];
    input = vis::Place({0, 0, 2, 1}, 2, 1, 8, 0, false, end);
    frame.tone_output = vis::Place({0, 0, 2, 1}, 2, 1, 8, 0, false, end);
    input.produced_frame = frame.tone_output.produced_frame = 0;
    input.draw_serial = frame.tone_output.draw_serial = 7;
    frame.tone_constants = {7, 2, .18f, 4.f, 200.f, 2.f, .75f, true, .6f, 1.5f};
    std::vector<uint8_t> bytes(end, 0);
    for (uint32_t i = 0; i < 16; ++i) {
        bytes[input.offset + i] = uint8_t(i + 1);
        bytes[frame.tone_output.offset + i] = uint8_t(i + 21);
    }
    std::string why;
    frame.tone_output.draw_serial = 8;
    Check(!writer.Write(frame, bytes, why), "tone pair rejects another draw's output");
    frame.tone_output.draw_serial = 7;
    frame.tone_output.produced_frame = 1;
    Check(!writer.Write(frame, bytes, why), "tone pair rejects another frame's output");
    frame.tone_output.produced_frame = 0;
    frame.tone_constants.peak = 0;
    Check(!writer.Write(frame, bytes, why), "tone pair rejects invalid draw constants");
    frame.tone_constants.peak = 4;
    frame.tone_constants.white_squared = 0;
    Check(!writer.Write(frame, bytes, why), "tone pair rejects invalid game white");
    frame.tone_constants.white_squared = 2;
    frame.tone_constants.brightness = 0;
    Check(!writer.Write(frame, bytes, why), "tone pair rejects invalid brightness");
    frame.tone_constants.brightness = .75f;
    frame.tone_constants.knee = 1;
    Check(!writer.Write(frame, bytes, why), "tone pair rejects invalid HDR shoulder");
    frame.tone_constants.knee = .6f;
    Check(!writer.Write(frame, std::span(bytes).first(bytes.size() - 1), why),
          "tone pair rejects an incomplete second readback");
    Check(writer.Write(frame, bytes, why) && writer.Finish(why), "valid tone pair writes after rejected inputs");
    const auto pixels = Read(take / "buffers/tone_curve/frame_0.bin");
    Check(pixels == std::string("\1\2\3\4\5\6\25\26\27\30\31\32\11\12\13\14\15\16\35\36\37\40\41\42", 24),
          "tone stream writes the two RGB halves per pixel");
    const auto metadata = Read(take / "buffers/tone_curve/meta.json");
    Check(metadata.contains("\"space\":\"linear-rec709-tone-curve-pair\"") &&
              metadata.contains("\"input_stage\":\"adapted-scene-linear-rec709\"") &&
              metadata.contains("\"output_stage\":\"curve-linear-rec709-before-bloom-grade-encode\"") &&
              metadata.contains("\"frame\":0,\"curve\":\"aces\"") &&
              metadata.contains("\"peak\":4,\"paper_white\":200,\"white_squared\":2,\"brightness\":0.75,\"hdr\":true") &&
              metadata.contains("\"highlights\":1.5"),
          "tone stream identifies its stages and the drawn curve's constants");
}
void FinalStreamAfterHdr(const fs::path& take) {
    vis::Writer writer;
    writer.Reset(take);
    uint64_t end = 0;
    const auto final = vis::Place({0, 0, 2, 1}, 2, 1, 4, 0, true, end);
    const auto hdr = vis::Place({0, 0, 2, 1}, 2, 1, 8, 0, false, end);
    std::vector<uint8_t> bytes(end);
    const std::array<uint8_t, 8> bgra{3, 2, 1, 255, 6, 5, 4, 255};
    std::copy(bgra.begin(), bgra.end(), bytes.begin() + final.offset);

    vis::Frame frame{};
    frame.planes[vis::kHdr] = hdr;
    std::string why;
    Check(writer.Write(frame, bytes, why), "native HDR frame with only the HDR plane");
    frame.planes[vis::kHdr] = {};
    frame.planes[vis::kFinal] = final;
    frame.index = 1;
    Check(writer.Write(frame, bytes, why), "first SDR final frame after HDR");
    frame.index = 2;
    Check(writer.Write(frame, bytes, why), "second SDR final frame after HDR");
    frame.index = 3;
    frame.planes[vis::kFinal] = {};
    frame.planes[vis::kHdr] = hdr;
    Check(writer.Write(frame, bytes, why) && writer.Finish(why), "return to HDR with only the HDR plane");

    const auto buffers = take / "buffers";
    Check(Read(buffers / "final/frame_1.bin") == std::string("\1\2\3\4\5\6", 6) &&
          Read(buffers / "final/frame_2.bin") == std::string("\1\2\3\4\5\6", 6),
          "both SDR frames export the same RGB byte order");
    Check(!fs::exists(buffers / "final/frame_0.bin") && !fs::exists(buffers / "final/frame_3.bin") &&
          Read(buffers / "final/meta.json").contains("\"frames\":[1,2]"), "HDR frames omit the final stream");
    Check(Read(buffers / "hdr/frame_0.bin").size() == 12 && Read(buffers / "hdr/frame_3.bin").size() == 12 &&
          Read(buffers / "hdr/meta.json").contains("\"frames\":[0,3]"), "HDR plane keeps its own layout");
}
}  // namespace

int main() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto take = fs::temp_directory_path() / ("larecomp-visual-unit-" + std::to_string(stamp));
    Options();
    FinalCapturePlan();
    ToneCurvePairRows();
    Classes();
    ReflectionIds();
    Writers(take);
    ToneCurveWriter(take / "tone-pair");
    FinalStreamAfterHdr(take / "hdr-switch");
    std::error_code ec;
    fs::remove_all(take, ec);
    std::cout << "capture_visual_test: " << checks << " checks, " << failed << " failed\n";
    return failed != 0;
}
