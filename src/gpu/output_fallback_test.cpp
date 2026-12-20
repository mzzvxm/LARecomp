#include "output_fallback.h"
#include "output_test_directory.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string_view>

using namespace mcla::gpu::output_fallback;

int main(int argc, char** argv) {
  OutputTestDirectory directory(argc, argv, "output-fallback-test");
  if (directory.path().empty()) {
    std::puts("FAIL: could not select a test directory");
    return 2;
  }
  const std::filesystem::path path = directory.path() / "output-fallback-test";
  std::error_code error;
  unsigned checks = 0, failures = 0;
  const auto check = [&](bool ok, const char* name) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL: %s\n", name); }
  };
  if (std::filesystem::exists(path)) {
    std::puts("FAIL: test marker already exists");
    return 2;
  }
  constexpr std::array kinds = {Kind::kTarget, Kind::kResolve, Kind::kUi,
                                 Kind::kPresentPair, Kind::kUpscaler, Kind::kFramebuffer};
  constexpr std::array names = {"render target", "resolve product", "UI layer",
                                 "frame generation image", "upscaler", "framebuffer"};
  check(DeviceKey("Apple M4", 0) == "Apple M4;0", "stable device key across starts");
  check(DeviceKey("Apple M4", 0) != DeviceKey("Apple M4 Pro", 0), "different GPU names have different keys");
  check(DeviceKey("Apple M4", 0) != DeviceKey("Apple M4", 1), "a reported driver change clears the key");
  check(DeviceKey("", 0).empty() && DeviceKey("Unknown", 0).empty(), "unknown device fails closed");
  const auto old_os = MetalDeviceKey("Apple M4", 0, "24A100");
  const auto new_os = MetalDeviceKey("Apple M4", 0, "24B200");
  check(!old_os.empty() && old_os != new_os, "macOS update changes the Metal driver key");
  check(MetalDeviceKey("Apple M4", 0, "").empty(), "unknown macOS build fails closed");
  {
    Session before(path, old_os, "build-a");
    check(before.Remember(5120, 2880, Kind::kTarget, error), "old OS records a failure");
    Session same(path, old_os, "build-a");
    check(same.Previous(5120, 2880, error) == Match::kYes, "same OS retains the failure");
    Session updated(path, new_os, "build-a");
    check(updated.Previous(5120, 2880, error) == Match::kNo, "new OS ignores the old failure");
    check(std::filesystem::remove(path, error) && !error, "OS test marker removed");
  }
  unsigned index = 0;
  for (Kind kind : kinds) {
    check(std::string_view(Name(kind)) == names[index], "failure log names the kind of allocation");
    Key key{"GPU \"one\"", "build-a", 5120 + index++, 2880};
    check(Read(path, key, error) == Match::kNo && !error, "no failure on first start");
    check(Record(path, key, kind, error) && !error, "failure is recorded");
    check(Read(path, key, error) == Match::kYes && !error, "next start sees failure");
    Key changed = key;
    changed.build = "build-b";
    check(Read(path, changed, error) == Match::kNo && !error, "new build clears the decision");
    changed = key;
    changed.device = "GPU two";
    check(Read(path, changed, error) == Match::kNo && !error, "another device is unaffected");
    changed = key;
    ++changed.height;
    check(Read(path, changed, error) == Match::kNo && !error, "another output is unaffected");
    check(Record(path, key, kind, error) && !error, "repeated failure is harmless");
  }
  {
    std::ofstream file(path, std::ios::binary | std::ios::app);
    file << "\"GPU other\" \"build-b\" 5120 2880 0\n"
            "\"GPU newer\" \"build-c\" 5120 2880 999\n"
            "incomplete record";
  }
  const Key fresh{"GPU three", "build-a", 6016, 3384};
  check(Read(path, fresh, error) == Match::kNo && !error, "bad lines do not affect another key");
  check(Read(path, {"GPU other", "build-b", 5120, 2880}, error) == Match::kYes && !error,
        "a valid line for another build remains available");
  check(Record(path, fresh, Kind::kTarget, error) && !error, "a new failure survives a truncated line");
  check(Read(path, fresh, error) == Match::kYes && !error, "new failure can be read on the next start");
  check(Read(path, {"GPU \"one\"", "build-a", 5120, 2880}, error) == Match::kYes && !error,
        "a valid key before damaged lines remains available");
  check(std::filesystem::remove(path, error) && !error, "test marker removed");
  {
    Session current(path, "GPU one", "build-a");
    check(current.Remember(5120, 2880, Kind::kTarget, error), "session records a new failure");
    check(current.Previous(5120, 2880, error) == Match::kNo,
          "the new record does not change the running session");
    Session next(path, "GPU one", "build-a");
    check(next.Previous(5120, 2880, error) == Match::kYes, "the next session sees it");
    Session updated(path, "GPU one", "build-b");
    check(updated.Previous(5120, 2880, error) == Match::kNo, "an update ignores the record");
  }
  check(std::filesystem::remove(path, error) && !error, "session marker removed");
  {
    Session current(path, "GPU one", "build-a");
    unsigned reported = 0;
    const auto notify = [&](uint32_t width, uint32_t height, Kind kind) {
      ++reported;
      check(current.Remember(width, height, kind, error), "present failure is recorded");
    };
    check(PresentImagesAvailable(true, 5120, 2880, notify) && reported == 0,
          "successful present images are not recorded as a failure");
    check(!PresentImagesAvailable(false, 5120, 2880, notify) && reported == 1,
          "a present-image allocation failure is reported once");
    Session next(path, "GPU one", "build-a");
    check(next.Previous(5120, 2880, error) == Match::kYes,
          "present failure is keyed to the output size on the next start");
    check(next.Previous(6880, 2880, error) == Match::kNo,
          "the wider window is not the output key");
  }
  check(std::filesystem::remove(path, error) && !error, "present marker removed");
  std::filesystem::path lock = path;
  lock += ".lock";
  check(std::filesystem::remove(lock, error) && !error, "test lock removed");
  std::printf("output_fallback_test: %u checks, %u failures\n", checks, failures);
  return failures ? 1 : 0;
}
