#include "output_guard.h"
#include "output_test_directory.h"
#include "temporal_output_scale.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <initializer_list>

using namespace mcla::gpu;

int main(int argc, char** argv) {
  OutputTestDirectory directory(argc, argv, "output-guard-test");
  if (directory.path().empty()) { std::puts("FAIL: could not select a test directory"); return 2; }
  const std::filesystem::path path = directory.path() / "output-guard-test";
  if (std::filesystem::exists(path)) { std::puts("FAIL: test marker already exists"); return 2; }
  unsigned count = 0, failed = 0;
  const auto check = [&](bool ok, const char* message) {
    ++count;
    if (!ok) { ++failed; std::printf("FAIL: %s\n", message); }
  };
  constexpr uint64_t budget = 20ull << 30;
  for (const bool metal : {false, true}) {
    for (uint32_t n = 1; n <= 60; ++n) {
      check(output_guard::BackendCeiling(Scale{n}, metal).n == n,
            "all backends keep scales through 4K");
    }
    check(output_guard::BackendCeiling(Scale{80}, metal).n == (metal ? 80u : 60u),
          "5K is admitted only on the backend with a memory guard");
    check(output_guard::BackendCeiling(Scale{120}, metal).n == (metal ? 120u : 60u),
          "8K is admitted only on the backend with a memory guard");
    for (const auto [width, height, expected] : {
             std::array{3840u, 2160u, 60u}, std::array{5120u, 2880u, metal ? 80u : 60u},
             std::array{7680u, 4320u, metal ? 120u : 60u}}) {
      RenderScaleChoice window{};
      window.window_width = width;
      window.window_height = height;
      check(UpscalerOutputForBackend(window, Scale{40}, metal).n == expected,
            "probe and prewarm use the backend's output ceiling");
    }
    check(UpscalerOutputForBackend(RenderScaleChoice{}, Scale{80}, metal).n == (metal ? 80u : 60u),
          "missing window also respects the backend ceiling");
  }
  {
    const auto quality = output_guard::RequestFor(5120, 2880, 4, true, false, true);
    check(quality.scene_width == 5120 && quality.scene_height == 2880 &&
              quality.scene_samples == 1 && quality.present_pairs == 4 &&
              quality.upscaler && quality.frame_generation,
          "upscaler request reserves a full-sized scene and generation images");
    const auto native = output_guard::RequestFor(6016, 3384, 4, false, false, false);
    check(native.scene_samples == 4 && !native.upscaler && !native.frame_generation,
          "plain rendering uses the player's MSAA without scaler or generation images");
    const auto kept = output_guard::RequestFor(5120, 2880, 8, true, true, false);
    check(kept.scene_samples == 8, "the debug MSAA override is included");
    const auto wider = output_guard::RequestFor(5120, 2880, 2, true, false, true, 6880, 2880);
    check(wider.present_width == 6880 && wider.present_height == 2880,
          "present images follow the full swap chain");
  }
  constexpr std::array sizes = {std::array{3840u, 2160u}, std::array{5120u, 2880u},
                                 std::array{6016u, 3384u}};
  std::error_code error;
  output_fallback::Session session(path, "GPU", "build");
  for (const auto size : sizes) {
    for (bool generation : {false, true}) {
      output_memory::Request request{size[0], size[1], size[0] * 2 / 3, size[1] * 2 / 3,
                                     1, 4, true, generation};
      const auto allowed = output_guard::Choose(request, 0, budget, session);
      check(!allowed.capped() && allowed.width == size[0] && allowed.height == size[1],
            "large reported budget keeps the requested size");
      const auto full = output_guard::Choose(request, budget, budget, session);
      if (size[0] == 3840) {
        check(!full.capped(), "4K is unchanged by this policy");
      } else {
        check(full.reason == output_guard::Reason::kBudget && full.width == 3840 && full.height == 2160,
              "existing allocations enforce the 4K cap");
      }
    }
  }
  constexpr std::array kinds = {output_fallback::Kind::kTarget, output_fallback::Kind::kResolve,
      output_fallback::Kind::kUi, output_fallback::Kind::kPresentPair, output_fallback::Kind::kUpscaler};
  uint32_t width = 5120;
  for (const auto kind : kinds) {
    output_memory::Request request{width++, 2880, 3400, 1908, 1, 4, true, false};
    check(session.Remember(request.output_width, request.output_height, kind, error),
          "essential failure is recorded");
    check(!output_guard::Choose(request, 0, budget, session).capped(),
          "the failed session keeps its current choice");
    output_fallback::Session next(path, "GPU", "build");
    const auto fallback = output_guard::Choose(request, 0, budget, next);
    check(fallback.reason == output_guard::Reason::kPreviousFailure && fallback.width == 3840 &&
          fallback.height == 2160, "the next launch uses 4K");
    output_fallback::Session updated(path, "GPU", "new build");
    check(!output_guard::Choose(request, 0, budget, updated).capped(), "a new build tries again");
  }
  check(std::filesystem::remove(path, error) && !error, "marker removed");
  std::filesystem::path lock = path;
  lock += ".lock";
  check(std::filesystem::remove(lock, error) && !error, "lock removed");
  std::printf("output_guard_test: %u checks, %u failures\n", count, failed);
  return failed ? 1 : 0;
}
