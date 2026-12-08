#include "denoiser_replay.h"

#include "mc_engine/cinematic/director/json.h"
#include "settings_ui/sha256.h"

#include <algorithm>
#include <chrono>
#include <iostream>

using mc::cinematic::director::Json;
using namespace mcla::gpu::denoiser_replay;
using larecomp::settings_ui::Sha256;
namespace fs = std::filesystem;

namespace {

Json Array(std::initializer_list<Json> items) {
  auto value = Json::Array();
  for (const auto& item : items) value.Push(item);
  return value;
}

bool Write(const fs::path& path, std::string_view text) {
  std::ofstream out(path, std::ios::binary);
  out.write(text.data(), std::streamsize(text.size()));
  out.close();
  return bool(out);
}

Json Frame(uint32_t id, uint32_t tick, uint32_t chunk, bool split_signal = false) {
  auto frame = Json::Object();
  frame.Set("frame_id", id);
  frame.Set("tick", tick);
  frame.Set("pose_id", "fixture-view");
  frame.Set("render_rect", Array({0, 0, 4, 2}));
  frame.Set("camera", Json::Object());
  frame.Set("scene", Json::Object()).Set("time_seconds", 7.0 + (tick - 40) / 60.0);
  auto& effect = frame.Set("effects", Json::Array()).Push(Json::Object());
  effect.Set("effect_id", "bounce");
  effect.Set("route", "per_pixel_trace");
  effect.Set("resource_rect", Array({0, 0, 4, 2}));
  effect.Set("valid_rect", Array({0, 0, 4, 2}));
  effect.Set("metadata", Json::Object()).Set("trace_divisor", 1);
  auto& planes = effect.Set("planes", Json::Array());
  uint32_t offset = 0;
  for (size_t i = 0; i < kPlaneNames.size(); ++i) {
    auto& plane = planes.Push(Json::Object());
    plane.Set("plane_type", kPlaneNames[i]);
    plane.Set("extent", Array({4, 2}));
    plane.Set("row_bytes", 4 * kPixelBytes[i]);
    plane.Set("origin", Array({0, 0}));
    plane.Set("crop", Array({0, 0, 4, 2}));
    auto& spans = plane.Set("spans", Json::Array());
    const bool split = i == 0 && split_signal;
    if (split) {
      auto& tail = spans.Push(Json::Object());
      tail.Set("chunk_id", chunk - 1);
      tail.Set("byte_offset", 192);
      tail.Set("row_start", 0);
      tail.Set("row_count", 1);
    }
    auto& span = spans.Push(Json::Object());
    span.Set("chunk_id", chunk);
    span.Set("byte_offset", offset);
    span.Set("row_start", split ? 1 : 0);
    span.Set("row_count", split ? 1 : 2);
    offset += (split ? 4 : 8) * kPixelBytes[i];
  }
  return frame;
}

Json Manifest(std::string_view a, std::string_view b) {
  auto m = Json::Object();
  m.Set("schema_version", 1);
  m.Set("take_id", "fixture");
  m.Set("scene_sha256", Sha256("fixture scene"));
  m.Set("api", "fixture");
  auto& fixed = m.Set("fixed_step", Json::Object());
  fixed.Set("numerator", 1);
  fixed.Set("denominator", 60);
  auto& chunks = m.Set("chunks", Json::Array());
  for (const auto bytes : {a, b}) {
    auto& c = chunks.Push(Json::Object());
    c.Set("codec", "none");
    c.Set("stored_bytes", bytes.size());
    c.Set("decoded_bytes", bytes.size());
    c.Set("sha256", Sha256(bytes));
  }
  auto& types = m.Set("plane_types", Json::Object());
  constexpr auto traced = "bounce.view_depth Z > 0; trace skips sky, vehicle-marked pixels and excluded surfaces";
  const auto declare = [&](size_t plane, std::string_view scalars, Json channels, Json units, Json spaces,
                           std::string_view convention, std::string_view validity) {
    auto& value = types.Set(kPlaneNames[plane], Json::Object());
    value.Set("scalar_format", scalars);
    value.Set("channels", std::move(channels));
    value.Set("units", std::move(units));
    value.Set("coordinate_space", std::move(spaces));
    value.Set("convention", convention);
    value.Set("validity", validity);
  };
  declare(0, "f16", Array({"R", "G", "B", "A"}), Array({"scene_linear", "scene_linear", "scene_linear", "1"}),
      Array({"none", "none", "none", "none"}),
      "pre-exposure diffuse irradiance term, multiplied by receiver albedo later; A is zero; miss uses the probe field", traced);
  declare(1, "f32", Array({"Z"}), Array({"m"}), Array({"view_axis"}), "positive_ahead; linear distance along the camera forward axis",
      "zero means not traced; positive for both hits and misses");
  declare(2, "f16", Array({"NX", "NY", "NZ", "roughness"}), Array({"1", "1", "1", "1"}), Array({"view", "view", "view", "none"}),
      "right/up/forward; signed unit view-space normal facing the camera; roughness is one", traced);
  declare(3, "f16", Array({"distance", "validity"}), Array({"m", "1"}), Array({"ray", "none"}),
      "ray length from the offset trace origin; 4096 is the probe fallback (miss or unusable hit); zero on skip",
      "validity 1 means traced, including fallback; validity 0 means skipped");
  return m;
}

bool Run(const fs::path& root) {
  std::string a(224, 'a'), b(160, 'b');
  const auto first = Frame(10, 40, 0), second = Frame(11, 41, 1, true);
  const auto base = Manifest(a, b);
  const auto chunk_a = root / "chunks/00000000.bin", chunk_b = root / "chunks/00000001.bin";
  if (!Write(chunk_a, a) || !Write(chunk_b, b)) return false;
  const auto prepare = [&](Json manifest, const Json& left, const Json& right) {
    const auto index = left.Dump() + "\n" + right.Dump() + "\n";
    manifest.Set("frames_sha256", Sha256(index));
    return Write(root / "manifest.json", manifest.Dump()) && Write(root / "frames.jsonl", index);
  };
  if (!prepare(base, first, second)) return false;
  TakeReader reader;
  std::array<uint8_t, 80> output{};
  if (!reader.Open(root) || reader.frames().size() != 2 || !reader.CopyPlane(1, 0, output, 40) ||
      output[0] != 'a' || output[31] != 'a' || output[32] != 0 || output[40] != 'b' || output[71] != 'b') {
    std::cerr << "valid take or pitched copy refused: " << reader.error() << '\n';
    return false;
  }
  std::cout << "valid two-chunk take with a split signal and pitched copy accepted\n";
  auto augmented_effect = first.Get("effects").at(0);
  auto augmented_planes = augmented_effect.Get("planes");
  const std::string augmented_a = a.substr(0, 192) + std::string(192, 'x');
  const std::string native_b(192, 'b');
  auto augmented_manifest = Manifest(augmented_a, native_b);
  auto augmented_types = augmented_manifest.Get("plane_types");
  struct AuxiliaryPlane { const char* name; const char* scalar; uint32_t channels; };
  uint32_t offset = 192;
  for (const auto& [name, scalar, channels] : {
           AuxiliaryPlane{"bounce.sample_direction", "f16", 4},
           AuxiliaryPlane{"bounce.guide_motion", "f16", 4},
           AuxiliaryPlane{"bounce.guide_normal_roughness", "u32", 1},
           AuxiliaryPlane{"bounce.guide_view_z", "f32", 1}}) {
    auto& type = augmented_types.Set(name, Json::Object());
    type.Set("scalar_format", scalar);
    auto labels = Json::Array(), units = Json::Array(), spaces = Json::Array();
    for (uint32_t i = 0; i < channels; ++i) {
      labels.Push(std::to_string(i));
      units.Push("1");
      spaces.Push("none");
    }
    type.Set("channels", std::move(labels));
    type.Set("units", std::move(units));
    type.Set("coordinate_space", std::move(spaces));
    type.Set("convention", "test");
    type.Set("validity", "all");
    const uint32_t row_bytes = channels == 4 ? 32 : 16;
    auto plane = augmented_planes.at(3);
    plane.Set("plane_type", name);
    plane.Set("row_bytes", row_bytes);
    auto span = plane.Get("spans").at(0);
    span.Set("byte_offset", offset);
    plane.Set("spans", Array({span}));
    augmented_planes.Push(std::move(plane));
    offset += 2 * row_bytes;
  }
  augmented_manifest.Set("plane_types", std::move(augmented_types));
  augmented_effect.Set("planes", std::move(augmented_planes));
  auto augmented_frame = first;
  augmented_frame.Set("effects", Array({augmented_effect}));
  if (!Write(chunk_a, augmented_a) || !Write(chunk_b, native_b) ||
      !prepare(augmented_manifest, augmented_frame, Frame(11, 41, 1)) ||
      !reader.Open(root) || !reader.CopyPlane(0, 0, output, 40) || output[0] != 'a') {
    std::cerr << "augmented take refused: " << reader.error() << '\n';
    return false;
  }
  std::cout << "take with guides and sample direction replays the legacy planes\n";
  if (!Write(chunk_a, a) || !Write(chunk_b, b) || !prepare(base, first, second)) return false;
  const auto footprint_refused = [&](std::span<uint8_t> bytes, uint32_t pitch) {
    if (!reader.Open(root)) return false;
    output.fill(0);
    const bool rejected = !reader.CopyPlane(1, 0, bytes, pitch) &&
        reader.error() == "invalid replay upload footprint" &&
        std::all_of(output.begin(), output.end(), [](uint8_t byte) { return byte == 0; });
    std::cout << "upload footprint refusal (pitch " << pitch << ", bytes " << bytes.size() << "): "
              << reader.error() << '\n';
    return rejected;
  };
  if (!footprint_refused(output, 31) || !footprint_refused(std::span(output).first(71), 40)) return false;
  const auto refused = [&](std::string_view label, std::string_view reason) {
    const bool expected = !reader.Open(root) && reader.frames().empty() && reader.error() == reason;
    std::cout << label << ": " << reader.error() << (expected ? "\n" : " (unexpected)\n");
    return expected;
  };
  auto wrong = b;
  wrong[0] = 'x';
  if (!Write(chunk_b, wrong) || !refused("bad hash", "chunk hash mismatch") || !Write(chunk_b, b)) return false;
  if (!fs::remove(chunk_b) || !refused("missing chunk file", "missing or truncated chunk")) return false;
  if (!Write(chunk_b, std::string_view(b).substr(0, b.size() - 1)) ||
      !refused("short chunk file", "missing or truncated chunk") || !Write(chunk_b, b)) return false;
  auto repeated = second;
  repeated.Set("frame_id", 10);
  const auto order_error = "repeated or unordered frame ID or nonconsecutive tick";
  if (!prepare(base, first, repeated) || !refused("repeated ID", order_error)) return false;
  const auto swapped_first = Frame(11, 40, 0), swapped_second = Frame(10, 41, 1, true);
  if (!prepare(base, swapped_first, swapped_second) ||
      !refused("swapped source frame", order_error)) return false;
  auto declaration = base;
  auto types = declaration.Get("plane_types");
  auto signal = types.Get("bounce.signal");
  signal.Set("scalar_format", "f32");
  types.Set("bounce.signal", std::move(signal));
  declaration.Set("plane_types", std::move(types));
  if (!prepare(declaration, first, second) || !refused("wrong plane type", "wrong native bounce plane type")) return false;
  auto oversized = first;
  oversized.Set("render_rect", Array({0, 0, 8193, 2}));
  if (!prepare(base, oversized, second) ||
      !refused("oversized extent", "invalid frame pose or oversized render extent")) return false;
  const auto with_effect = [](Json frame, Json effect) {
    frame.Set("effects", Array({std::move(effect)}));
    return frame;
  };
  auto effect = first.Get("effects").at(0);
  effect.Set("resource_rect", Array({0, 0, 8193, 2}));
  effect.Set("valid_rect", effect.Get("resource_rect"));
  if (!prepare(base, with_effect(first, effect), second) ||
      !refused("oversized resource grid", "unsupported bounce layout or oversized extent")) return false;
  const auto with_last_plane = [&](std::string_view key, Json value) {
    auto item = first.Get("effects").at(0);
    const auto& original = item.Get("planes");
    auto planes = Json::Array();
    for (size_t i = 0; i < 3; ++i) planes.Push(original.at(i));
    auto last = original.at(3);
    last.Set(key, std::move(value));
    planes.Push(std::move(last));
    item.Set("planes", std::move(planes));
    return with_effect(first, std::move(item));
  };
  if (!prepare(base, with_last_plane("extent", Array({8193, 2})), second) ||
      !refused("oversized plane extent", "unsupported bounce plane layout or oversized extent")) return false;
  if (!prepare(base, with_last_plane("plane_type", "bounce.signal"), second) ||
      !refused("duplicated plane name", "duplicated bounce plane")) return false;
  auto unknown_manifest = base;
  auto unknown_types = unknown_manifest.Get("plane_types");
  unknown_types.Set("bounce.unknown", unknown_types.Get("bounce.hit"));
  unknown_manifest.Set("plane_types", std::move(unknown_types));
  if (!prepare(unknown_manifest, with_last_plane("plane_type", "bounce.unknown"), second) ||
      !refused("unknown plane name", "unsupported bounce plane")) return false;
  auto guide_manifest = base;
  auto guide_types = guide_manifest.Get("plane_types");
  guide_types.Set("bounce.guide_view_z", guide_types.Get("bounce.hit"));
  guide_manifest.Set("plane_types", std::move(guide_types));
  if (!prepare(guide_manifest, with_last_plane("plane_type", "bounce.guide_view_z"), second) ||
      !refused("missing native plane", "missing native bounce plane")) return false;
  auto truncated = base;
  auto chunks = truncated.Get("chunks");
  auto last = chunks.at(1);
  last.Set("stored_bytes", b.size() - 1);
  last.Set("decoded_bytes", b.size() - 1);
  truncated.Set("chunks", Array({chunks.at(0), last}));
  if (!prepare(truncated, first, second) || !refused("truncated span", "truncated or invalid plane span")) return false;
  last.Set("codec", "compressed");
  truncated.Set("chunks", Array({chunks.at(0), last}));
  return prepare(truncated, first, second) && refused("unsupported codec", "unsupported chunk codec");
}

}  // namespace

int main(int argc, char** argv) {
  const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto root = argc == 2 ? fs::path(argv[1]) : fs::temp_directory_path() / ("bounce-replay-" + std::to_string(id));
  if (!fs::create_directory(root) || !fs::create_directory(root / "chunks")) return 1;
  const bool passed = Run(root);
  // The directory was made by this invocation and is empty apart from the fixture files.
  for (const auto* file : {"manifest.json", "frames.jsonl", "chunks/00000000.bin", "chunks/00000001.bin", "chunks"}) {
    fs::remove(root / file);
  }
  fs::remove(root);
  return passed ? 0 : 1;
}
