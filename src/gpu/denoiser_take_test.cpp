#include "denoiser_take.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <iterator>
#include <limits>

#include "settings_ui/sha256.h"

namespace {

namespace dc = mcla::gpu::denoiser_capture;
using namespace std::string_view_literals;

constexpr std::array channel{"value"sv}, unit{"1"sv}, space{"none"sv};
constexpr dc::PlaneType kPlane{"test.signal", "u8", 1, channel, unit, space, "identity", "all"};
constexpr uint32_t kWidth = 8191, kPitch = kWidth + 1, kHeight = 2050;

std::string Read(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

dc::Effect Pattern(uint32_t width, uint32_t height, uint32_t pitch, std::string_view id) {
  dc::Effect effect;
  effect.id = id;
  effect.route = "synthetic";
  effect.resource = effect.valid = {0, 0, width, height};
  effect.planes.push_back({&kPlane, effect.resource, effect.valid, pitch, 0});
  effect.pixels.resize(size_t(pitch) * height, 0xff);
  for (uint32_t row = 0; row < height; ++row) {
    std::fill_n(effect.pixels.begin() + size_t(row) * pitch, width, uint8_t(row % 17));
  }
  return effect;
}

bool GoodTake(const dc::TakeSpec& spec) {
  dc::Frame first;
  first.id = 9;
  first.update = 20;
  first.render = {0, 0, kWidth, kHeight};
  first.effects.push_back(Pattern(kWidth, kHeight, kPitch, "first"));
  first.effects.push_back(Pattern(2, 1, 4, "second"));
  dc::Frame second;
  second.id = 10;
  second.update = 21;
  second.render = {0, 0, 2, 1};
  second.effects.push_back(Pattern(2, 1, 4, "first"));
  dc::TakeWriter writer;
  const dc::DeviceInfo device{"synthetic", "fixture", "1"};
  if (!writer.Open(spec, device) || !writer.CheckSpace(kWidth * kHeight + 2) ||
      !writer.Append(first) || !writer.Append(second) ||
      std::filesystem::exists(spec.directory / "manifest.json") || !writer.Finish()) {
    std::cerr << writer.error() << '\n';
    return false;
  }

  const auto a = Read(spec.directory / "chunks/00000000.bin");
  const auto b = Read(spec.directory / "chunks/00000001.bin");
  const auto frames = Read(spec.directory / "frames.jsonl");
  const auto manifest = Read(spec.directory / "manifest.json");
  constexpr uint32_t rows_a = dc::kChunkBytes / kWidth;
  if (a.size() != size_t(rows_a) * kWidth || b.size() != (kHeight - rows_a) * kWidth + 4 ||
      a.find(char(0xff)) != a.npos || b.find(char(0xff)) != b.npos ||
      b.back() != '\0') return false;
  for (uint32_t row = 0; row < kHeight; ++row) {
    const auto& chunk = row < rows_a ? a : b;
    if (chunk[(row < rows_a ? row : row - rows_a) * kWidth] != char(row % 17)) return false;
  }
  using larecomp::settings_ui::Sha256;
  return frames.ends_with('\n') && frames.find("\"frame_id\":9,\"tick\":20") != frames.npos &&
         frames.find("\"frame_id\":10,\"tick\":21") != frames.npos &&
         frames.find("\"chunk_id\":1,\"byte_offset\":0,\"row_start\":2048,\"row_count\":2") != frames.npos &&
         manifest.find("\"fixed_step\":{\"numerator\":1,\"denominator\":60}") != manifest.npos &&
         manifest.find("\"frames_sha256\":\"" + Sha256(frames) + '"') != manifest.npos &&
         manifest.find(Sha256(a)) != manifest.npos && manifest.find(Sha256(b)) != manifest.npos;
}

bool FailedTake(dc::TakeSpec spec) {
  spec.directory += "-failed";
  dc::TakeWriter writer;
  if (!writer.Open(spec, {"synthetic", "fixture", "1"})) return false;
  dc::Frame frame;
  frame.id = 9;
  frame.update = 20;
  frame.render = {0, 0, 2, 1};
  frame.effects.push_back(Pattern(2, 1, 4, "first"));
  if (!writer.Append(frame)) return false;
  frame.id = 10;
  frame.update = 22;
  return !writer.Append(frame) && !writer.Finish() && !std::filesystem::exists(spec.directory / "manifest.json");
}

bool RefusedSpace(dc::TakeSpec spec) {
  spec.directory += "-space";
  const dc::DeviceInfo device{"synthetic", "fixture", "1"};
  dc::TakeWriter missing;
  auto child = spec;
  child.directory /= "take";
  if (missing.Open(child, device) || missing.error() != "could not create a new take directory") return false;

  dc::TakeWriter writer;
  return writer.Open(spec, device) && !writer.CheckSpace(std::numeric_limits<uintmax_t>::max()) &&
         writer.error() == "not enough free space for the take" && !writer.Finish() &&
         !std::filesystem::exists(spec.directory / "manifest.json");
}

bool TakeStartingDuringTrace() {
  dc::TakeSpec take;
  take.first_update = 20;
  const dc::TakeSpec* active = nullptr;
  const auto* before_start = active;
  active = &take;
  using dc::PresentedFrame;
  return dc::DecidePresentedFrame(true, 19, active->first_update, 0, before_start != nullptr) == PresentedFrame::kIgnore &&
         dc::DecidePresentedFrame(true, 20, active->first_update, 0, false) == PresentedFrame::kMissing &&
         dc::DecidePresentedFrame(true, 21, active->first_update, 1, false) == PresentedFrame::kMissing &&
         dc::DecidePresentedFrame(true, 20, active->first_update, 0, true) == PresentedFrame::kAccept;
}

}  // namespace

int main(int argc, char** argv) {
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto path = argc == 2 ? std::filesystem::path(argv[1]) :
      std::filesystem::temp_directory_path() / ("denoiser-take-test-" + std::to_string(nonce));
  dc::TakeSpec spec;
  spec.directory = path;
  spec.scene_sha256 = std::string(64, 'a');
  spec.scene_name = "fixture";
  spec.game_commit = std::string(40, 'b');
  spec.gi_setting = "ultra";
  spec.first_update = 20;
  spec.step_ticks = 831250;
  spec.ticks_per_second = 49875000;
  spec.frame_count = 2;
  std::error_code error;
  auto failed = path;
  failed += "-failed";
  auto space = path;
  space += "-space";
  if (std::filesystem::exists(path, error) || std::filesystem::exists(failed, error) ||
      std::filesystem::exists(space, error) || error) {
    std::cerr << "test directories must be new\n";
    return 1;
  }
  if (!TakeStartingDuringTrace()) {
    std::cerr << "denoiser take start did not ignore a frame before the first update or catch a missing required frame\n";
    return 1;
  }
  const bool passed = GoodTake(spec) && FailedTake(spec) && RefusedSpace(spec);
  std::filesystem::remove_all(failed, error);
  std::filesystem::remove_all(space, error);
  if (argc != 2 || !passed) std::filesystem::remove_all(path, error);
  if (!passed) {
    std::cerr << "denoiser take writer failed\n";
    return 1;
  }
  std::cout << "denoiser take writer passed\n";
}
