#include "capture_visual.h"
#include "tone_curve_pair.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>

namespace mc::cinematic::capture::visual {

static_assert(std::endian::native == std::endian::little);

namespace {
const char* AbsenceName(Absence reason) {
    switch (reason) {
    case Absence::kOff: return "off";
    case Absence::kNotUsed: return "not-used";
    case Absence::kUnavailable: return "unavailable";
    default: return nullptr;
    }
}
const char* SamplingName(Sampling sampling) {
    switch (sampling) {
    case Sampling::kPoint: return "point";
    case Sampling::kLinear: return "linear";
    case Sampling::kAnisotropic: return "anisotropic";
    case Sampling::kMinLinear: return "min-linear-mag-point";
    case Sampling::kMagLinear: return "min-point-mag-linear";
    case Sampling::kDepthAware: return "depth-aware";
    case Sampling::kBilateral: return "bilateral-3x3";
    default: return nullptr;
    }
}
const char* StageName(Stage stage) {
    switch (stage) {
    case Stage::kRaw: return "raw";
    case Stage::kFiltered: return "filtered";
    case Stage::kHistory: return "history";
    default: return nullptr;
    }
}
}  // namespace

bool ParseBuffers(std::string_view text, uint32_t& mask) {
    mask = 0;
    if (text.empty() || text == "off") return true;
    if (text == "all") {
        mask = (1u << kCount) - 1;
        return true;
    }
    for (;;) {
        const size_t comma = text.find(',');
        const auto name = text.substr(0, comma);
        const auto it = std::find_if(kStreams.begin(), kStreams.end(),
                                    [name](const Stream& stream) { return name == stream.name; });
        if (it == kStreams.end()) return false;
        const uint32_t bit = 1u << (it - kStreams.begin());
        if (mask & bit) return false;
        mask |= bit;
        if (comma == text.npos) return true;
        text.remove_prefix(comma + 1);
    }
}

LumaCrop ScaleCrop(LumaCrop crop, uint32_t from_w, uint32_t from_h,
                   uint32_t to_w, uint32_t to_h) {
    if (!crop.width) return {0, 0, to_w, to_h};
    if (!crop.Fits(from_w, from_h)) return {};
    const uint32_t x = uint64_t(crop.x) * to_w / from_w;
    const uint32_t y = uint64_t(crop.y) * to_h / from_h;
    const uint32_t right = (uint64_t(crop.x + crop.width) * to_w + from_w - 1) / from_w;
    const uint32_t bottom = (uint64_t(crop.y + crop.height) * to_h + from_h - 1) / from_h;
    return {x, y, right - x, bottom - y};
}

Plane Place(LumaCrop crop, uint32_t width, uint32_t height, uint32_t pixel_bytes,
            uint32_t channel_offset, bool swap_rb, uint64_t& end) {
    const uint32_t pitch = Align(uint64_t(crop.width) * pixel_bytes, 256);
    const uint64_t offset = Align(end, 512);
    end = offset + uint64_t(pitch) * crop.height;
    return {crop, width, height, pitch, pixel_bytes, channel_offset, offset, swap_rb};
}

void Writer::Reset(const std::filesystem::path& take) {
    root_ = take / "buffers";
    streams_ = {};
    row_ = {};
}

bool Writer::Write(const Frame& frame, std::span<const uint8_t> data, std::string& why) {
    struct Before {
        Plane plane;
        size_t frames, empty, missing, origins, tone_constants;
        bool file_created = false;
        bool folder_created = false;
    };
    std::array<Before, kCount> before{};
    for (size_t i = 0; i < kCount; ++i) {
        const auto& w = streams_[i];
        before[i] = {w.plane, w.frames.size(), w.empty_frames.size(), w.missing.size(), w.origins.size(),
                     w.tone_constants.size(), false, false};
    }
    const bool root_existed = std::filesystem::exists(root_);
    const auto rollback = [&]() {
        for (size_t i = 0; i < kCount; ++i) {
            auto& w = streams_[i];
            const auto& b = before[i];
            if (b.file_created) {
                std::error_code ec;
                std::filesystem::remove(root_ / kStreams[i].name /
                                        ("frame_" + std::to_string(frame.index) + ".bin"), ec);
            }
            if (b.folder_created) {
                std::error_code ec;
                std::filesystem::remove(root_ / kStreams[i].name, ec);
            }
            w.plane = b.plane;
            w.frames.resize(b.frames);
            w.empty_frames.resize(b.empty);
            w.missing.resize(b.missing);
            w.origins.resize(b.origins);
            w.tone_constants.resize(b.tone_constants);
        }
        if (!root_existed) {
            std::error_code ec;
            std::filesystem::remove(root_, ec);
        }
        return false;
    };
    for (size_t i = 0; i < kCount; ++i) {
        const Plane& plane = frame.planes[i];
        const bool empty = (frame.empty & kAtmosphereMask & (1u << i)) != 0;
        const Absence absent = frame.absent[i];
        if (i == kToneCurve && bool(plane.crop.width) != bool(frame.tone_output.crop.width)) {
            why = "tone_curve needs both readbacks";
            return rollback();
        }
        if (!plane.crop.width && !empty && absent == Absence::kNone) continue;
        const Stream& stream = kStreams[i];
        Written& written = streams_[i];
        if ((empty && plane.crop.width) ||
            (absent != Absence::kNone && (empty || plane.crop.width || !AbsenceName(absent))) ||
            (plane.stage != Stage::kUnspecified && !StageName(plane.stage)) ||
            (plane.produced_frame != INT64_MIN && plane.produced_frame >= 0 &&
             uint64_t(plane.produced_frame) > frame.index) ||
            (!written.frames.empty() && frame.index <= written.frames.back()) ||
            (!written.empty_frames.empty() && frame.index <= written.empty_frames.back()) ||
            (!written.missing.empty() && frame.index <= written.missing.back().frame)) {
            why = std::string(stream.name) + " had an invalid or out-of-order frame";
            return rollback();
        }
        if (empty) {
            written.empty_frames.push_back(frame.index);
            continue;
        }
        if (absent != Absence::kNone) {
            written.missing.push_back({frame.index, absent});
            continue;
        }
        const auto folder = root_ / stream.name;
        const uint32_t output_bytes = stream.channels * stream.channel_bytes;
        const uint32_t input_bytes = i == kShadowMask ? 1u : i == kToneCurve ? 6u : output_bytes;
        const uint64_t bytes = uint64_t(plane.row_pitch) * plane.crop.height;
        if (!plane.crop.Fits(plane.width, plane.height) ||
            uint64_t(plane.channel_offset) + input_bytes > plane.pixel_bytes ||
            (i >= kShadowMask && i <= kDepth &&
             ((!plane.frame_width || !plane.frame_height) ||
              (i != kDepth && !SamplingName(plane.sampling)))) ||
            (i == kDepth && ((!plane.render_width || !plane.render_height) ||
                             (plane.depth_grid != DepthGrid::kFull && plane.depth_grid != DepthGrid::kReduced &&
                              plane.depth_grid != DepthGrid::kRotating) ||
                             (plane.depth_grid == DepthGrid::kRotating && plane.depth_phase > 3))) ||
            (i == kMirror && (!plane.frame_width || !plane.frame_height)) ||
            (plane.swap_rb && stream.channels != 3) ||
            uint64_t(plane.crop.width) * plane.pixel_bytes > plane.row_pitch ||
            plane.offset > data.size() || bytes > data.size() - plane.offset) {
            why = std::string(stream.name) + " has an invalid readback layout";
            return rollback();
        }
        if (i == kToneCurve) {
            const Plane& second = frame.tone_output;
            const auto& constants = frame.tone_constants;
            const uint64_t second_bytes = uint64_t(second.row_pitch) * second.crop.height;
            if (plane.pixel_bytes != 8 || second.pixel_bytes != 8 || plane.swap_rb || second.swap_rb ||
                plane.channel_offset || second.channel_offset || second.width != plane.width ||
                second.height != plane.height || second.crop.x != plane.crop.x || second.crop.y != plane.crop.y ||
                second.crop.width != plane.crop.width || second.crop.height != plane.crop.height ||
                uint64_t(second.crop.width) * second.pixel_bytes > second.row_pitch ||
                second.offset > data.size() || second_bytes > data.size() - second.offset ||
                frame.index > uint64_t(INT64_MAX) || plane.produced_frame != int64_t(frame.index) ||
                second.produced_frame != int64_t(frame.index) ||
                !constants.draw_serial || plane.draw_serial != constants.draw_serial ||
                second.draw_serial != constants.draw_serial || constants.curve > 3 ||
                !std::isfinite(constants.grey) || constants.grey < 0.0f ||
                !std::isfinite(constants.peak) || constants.peak <= 0.0f ||
                !std::isfinite(constants.paper_white) || constants.paper_white <= 0.0f ||
                !std::isfinite(constants.white_squared) || constants.white_squared <= 0.0f ||
                !std::isfinite(constants.brightness) || constants.brightness <= 0.0f ||
                !std::isfinite(constants.knee) || !std::isfinite(constants.highlights) ||
                (constants.hdr && (constants.knee <= 0.0f || constants.knee >= 1.0f ||
                                   constants.highlights <= 0.0f))) {
                why = "tone_curve readbacks or draw constants do not match";
                return rollback();
            }
        }
        if (written.frames.empty()) {
            std::error_code ec;
            before[i].folder_created = std::filesystem::create_directories(folder, ec);
            if (ec) {
                why = std::string("cannot create buffers/") + stream.name + ": " + ec.message();
                return rollback();
            }
            written.plane = plane;
        } else {
            const auto& old = written.plane;
            if (plane.width != old.width ||
                plane.height != old.height || plane.crop.x != old.crop.x || plane.crop.y != old.crop.y ||
                plane.crop.width != old.crop.width || plane.crop.height != old.crop.height ||
                plane.alternate != old.alternate || plane.sampling != old.sampling ||
                plane.frame_width != old.frame_width || plane.frame_height != old.frame_height ||
                plane.depth_grid != old.depth_grid || plane.render_width != old.render_width ||
                plane.render_height != old.render_height) {
                why = std::string(stream.name) + " changed layout or source";
                return rollback();
            }
        }
        const auto path = folder / ("frame_" + std::to_string(frame.index) + ".bin");
        if (std::filesystem::exists(path)) {
            why = std::string("frame already exists: ") + path.string();
            return rollback();
        }
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        before[i].file_created = bool(file);
        const size_t row_bytes = size_t(plane.crop.width) * output_bytes;
        for (uint32_t y = 0; y < plane.crop.height && file; ++y) {
            const uint8_t* src = data.data() + plane.offset + size_t(y) * plane.row_pitch;
            if (i == kToneCurve) {
                const auto& other = frame.tone_output;
                const uint8_t* second = data.data() + other.offset + size_t(y) * other.row_pitch;
                row_.resize(row_bytes);
                if (!PackToneCurveRow({src, size_t(plane.crop.width) * 8},
                                      {second, size_t(plane.crop.width) * 8}, row_, plane.crop.width)) {
                    why = "cannot pack tone_curve row";
                    file.close();
                    return rollback();
                }
                file.write(reinterpret_cast<const char*>(row_.data()), row_bytes);
                continue;
            }
            if (i != kShadowMask && i != kDepth && !plane.swap_rb && output_bytes == plane.pixel_bytes) {
                file.write(reinterpret_cast<const char*>(src), row_bytes);
                continue;
            }
            row_.resize(row_bytes);
            for (uint32_t x = 0; x < plane.crop.width; ++x) {
                const auto* pixel = src + size_t(x) * plane.pixel_bytes + plane.channel_offset;
                auto* dst = row_.data() + size_t(x) * output_bytes;
                if (i == kShadowMask) {
                    const float visibility = std::min(1.0f, float(pixel[0]) * (2.0f / 255.0f));
                    std::memcpy(dst, &visibility, sizeof(visibility));
                } else if (i == kDepth) {
                    uint32_t bits;
                    std::memcpy(&bits, pixel, sizeof(bits));
                    bits &= ~plane.depth_tag_mask;
                    std::memcpy(dst, &bits, sizeof(bits));
                } else if (plane.swap_rb) {
                    const uint32_t n = stream.channel_bytes;
                    std::copy_n(pixel + 2 * n, n, dst);
                    std::copy_n(pixel + n, n, dst + n);
                    std::copy_n(pixel, n, dst + 2 * n);
                } else {
                    std::copy_n(pixel, output_bytes, dst);
                }
            }
            file.write(reinterpret_cast<const char*>(row_.data()), row_bytes);
        }
        file.close();
        if (!file) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
            why = std::string("cannot write buffers/") + stream.name + "/" + path.filename().string();
            return rollback();
        }
        written.frames.push_back(frame.index);
        if (i == kToneCurve) written.tone_constants.push_back(frame.tone_constants);
        if (i >= kShadowMask || plane.produced_frame != INT64_MIN || plane.stage != Stage::kUnspecified || plane.renderer_age != UINT64_MAX) {
            written.origins.push_back({frame.index, plane.produced_frame, plane.stage, plane.depth_grid, plane.depth_phase, plane.renderer_age});
        }
    }
    return true;
}

bool Writer::Finish(std::string& why) {
    for (size_t i = 0; i < kCount; ++i) {
        const Written& written = streams_[i];
        if (written.frames.empty() && written.empty_frames.empty() && written.missing.empty()) continue;
        const Stream& stream = kStreams[i];
        const auto folder = root_ / stream.name;
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        if (ec) {
            why = std::string("cannot create buffers/") + stream.name + ": " + ec.message();
            return false;
        }
        const auto temp = folder / "meta.json.tmp";
        std::ofstream file(temp, std::ios::binary);
        file << "{\"w\":" << written.plane.crop.width << ",\"h\":" << written.plane.crop.height
             << ",\"channels\":" << stream.channels << ",\"encoding\":\"" << stream.encoding
             << "\",\"space\":\"" << stream.space << "\",\"frames\":[";
        for (size_t n = 0; n < written.frames.size(); ++n) {
            if (n) file << ',';
            file << written.frames[n];
        }
        file << ']';
        if (i == kToneCurve && !written.frames.empty()) {
            constexpr const char* names[] = {"game", "gt7", "aces", "agx"};
            file << ",\"input_stage\":\"adapted-scene-linear-rec709\""
                    ",\"output_stage\":\"curve-linear-rec709-before-bloom-grade-encode\",\"constants\":[";
            file << std::setprecision(std::numeric_limits<float>::max_digits10);
            for (size_t n = 0; n < written.frames.size(); ++n) {
                if (n) file << ',';
                const auto& c = written.tone_constants[n];
                file << "{\"frame\":" << written.frames[n] << ",\"curve\":\"" << names[c.curve]
                     << "\",\"grey\":" << c.grey << ",\"peak\":" << c.peak
                     << ",\"paper_white\":" << c.paper_white << ",\"white_squared\":" << c.white_squared
                     << ",\"brightness\":" << c.brightness << ",\"hdr\":" << (c.hdr ? "true" : "false")
                     << ",\"knee\":" << c.knee << ",\"highlights\":" << c.highlights << '}';
            }
            file << ']';
        }
        if (i == kFinal && !written.frames.empty()) {
            const auto& p = written.plane;
            file << ",\"source_grid\":{\"source_w\":" << p.width << ",\"source_h\":" << p.height
                 << ",\"x\":" << p.crop.x << ",\"y\":" << p.crop.y << '}';
        }
        if (i >= kShadowMask && i <= kShadowContact && !written.frames.empty()) {
            const auto& p = written.plane;
            file << ",\"sampling\":{\"filter\":\"" << SamplingName(p.sampling)
                 << "\",\"frame_w\":" << p.frame_width << ",\"frame_h\":" << p.frame_height
                 << ",\"source_w\":" << p.width << ",\"source_h\":" << p.height
                 << ",\"x\":" << p.crop.x << ",\"y\":" << p.crop.y
                 << ",\"scale_x\":[" << p.width << ',' << p.frame_width << ']'
                 << ",\"scale_y\":[" << p.height << ',' << p.frame_height << "]}";
        }
        if (i == kShadowMask) file << ",\"transform\":\"clamp(stored * 2, 0, 1)\"";
        if (i == kDepth) file << ",\"transform\":\"strip-depth-tags\"";
        if (i == kDepth && !written.frames.empty()) {
            const auto& p = written.plane;
            const char* rule = p.depth_grid == DepthGrid::kFull ? "full"
                             : p.depth_grid == DepthGrid::kRotating ? "rotating-2x2" : "mean-or-nearest-2x2";
            file << ",\"sampling\":{\"rule\":\"" << rule
                 << "\",\"frame_w\":" << p.frame_width << ",\"frame_h\":" << p.frame_height
                 << ",\"render_w\":" << p.render_width << ",\"render_h\":" << p.render_height
                 << ",\"block\":" << (p.depth_grid == DepthGrid::kFull ? 1 : 2)
                 << ",\"source_w\":" << p.width << ",\"source_h\":" << p.height
                 << ",\"x\":" << p.crop.x << ",\"y\":" << p.crop.y
                 << ",\"scale_x\":[" << p.width << ',' << p.frame_width << ']'
                 << ",\"scale_y\":[" << p.height << ',' << p.frame_height << "]}";
        }
        if (i == kMirror && !written.frames.empty()) {
            const auto& p = written.plane;
            file << ",\"source_grid\":{\"source_w\":" << p.width << ",\"source_h\":" << p.height
                 << ",\"x\":" << p.crop.x << ",\"y\":" << p.crop.y
                 << ",\"frame_w\":" << p.frame_width << ",\"frame_h\":" << p.frame_height
                 << ",\"mapping\":\"independent-target\"}";
        }
        if (!written.missing.empty()) {
            file << ",\"absent\":[";
            for (size_t n = 0; n < written.missing.size(); ++n) {
                if (n) file << ',';
                const auto& missing = written.missing[n];
                file << "{\"frame\":" << missing.frame << ",\"reason\":\"" << AbsenceName(missing.reason) << "\"}";
            }
            file << ']';
        }
        if (!written.origins.empty()) {
            file << ",\"origins\":[";
            for (size_t n = 0; n < written.origins.size(); ++n) {
                if (n) file << ',';
                const auto& origin = written.origins[n];
                file << "{\"frame\":" << origin.frame;
                if (origin.produced_frame != INT64_MIN) file << ",\"produced_frame\":" << origin.produced_frame;
                if (i == kMirror && origin.produced_frame >= 0)
                    file << ",\"age_updates\":" << origin.frame - uint64_t(origin.produced_frame);
                if (origin.stage != Stage::kUnspecified) file << ",\"stage\":\"" << StageName(origin.stage) << '"';
                if (origin.depth_grid == DepthGrid::kRotating) file << ",\"phase\":" << origin.depth_phase;
                if (origin.renderer_age != UINT64_MAX) file << ",\"renderer_age\":" << origin.renderer_age;
                file << '}';
            }
            file << ']';
        }
        if (kAtmosphereMask & (1u << i)) {
            const auto& plane = written.plane;
            file << ",\"domain\":\"atmosphere-light-v1\",\"source_w\":" << plane.width
                 << ",\"source_h\":" << plane.height << ",\"x\":" << plane.crop.x << ",\"y\":" << plane.crop.y
                 << ",\"empty_frames\":[";
            for (size_t n = 0; n < written.empty_frames.size(); ++n) {
                if (n) file << ',';
                file << written.empty_frames[n];
            }
            file << ']';
        }
        if (i == kRefl) {
            file << ",\"source\":\"" << (written.plane.alternate ? "car-rt-history" : "ssr-resolve-input") << '"';
        }
        if (i == kLocalShadowHit) {
            file << ",\"channel_names\":[\"blocker_metres\",\"emitter_metres\",\"radius_metres\",\"eligible\"]";
        }
        if (i == kRoadRefl) {
            const auto& plane = written.plane;
            file << ",\"domain\":\"road-reflection-lobe-v1\",\"channel_names\":[\"combined_luma\",\"screen_confidence\"]"
                 << ",\"source_w\":" << plane.width << ",\"source_h\":" << plane.height;
            if (plane.crop.x || plane.crop.y || plane.crop.width != plane.width || plane.crop.height != plane.height) {
                file << ",\"x\":" << plane.crop.x << ",\"y\":" << plane.crop.y;
            }
        }
        if (i == kReflHit) {
            const auto& plane = written.plane;
            file << ",\"domain\":\"reflection-hit-v1\",\"source\":\""
                 << (plane.alternate ? "native-material" : "surface-trace") << '"'
                 << ",\"source_w\":" << plane.width << ",\"source_h\":" << plane.height;
            if (plane.crop.x || plane.crop.y || plane.crop.width != plane.width || plane.crop.height != plane.height) {
                file << ",\"x\":" << plane.crop.x << ",\"y\":" << plane.crop.y;
            }
            file << ",\"channel_names\":[\"visible\",\"rt_query\"],\"ids\":{"
                    "\"0\":\"none\",\"1\":\"ssr_vehicle\",\"2\":\"ssr_building\",\"3\":\"ssr_road\","
                    "\"4\":\"ssr_sky\",\"5\":\"ssr_emissive\",\"6\":\"ssr_other\","
                    "\"7\":\"road_view\",\"8\":\"environment\","
                    "\"16\":\"rt_city_unclassified\",\"17\":\"rt_city_world\",\"18\":\"rt_city_road\","
                    "\"19\":\"rt_city_wet_road\",\"20\":\"rt_city_sidewalk\",\"21\":\"rt_city_terrain\","
                    "\"22\":\"rt_city_lod\",\"23\":\"rt_city_foliage\",\"24\":\"rt_city_paint\","
                    "\"25\":\"rt_city_chrome\",\"26\":\"rt_city_metal\",\"27\":\"rt_city_glass\","
                    "\"28\":\"rt_city_skin\",\"29\":\"rt_city_emissive\",\"30\":\"rt_city_interior\","
                    "\"31\":\"rt_city_water\",\"32\":\"rt_car\",\"33\":\"rt_miss\",\"34\":\"rt_city_unresolved\","
                    "\"35\":\"rt_car_shaded\",\"36\":\"ssr_reuse\"}";
        }
        file << "}\n";
        file.close();
        if (file) std::filesystem::rename(temp, folder / "meta.json", ec);
        if (!file || ec) {
            why = std::string("cannot publish buffers/") + stream.name + "/meta.json";
            std::filesystem::remove(temp, ec);
            return false;
        }
    }
    return true;
}

}  // namespace mc::cinematic::capture::visual
