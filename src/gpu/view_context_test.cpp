#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "view_context.h"

using namespace mcla::gpu;
namespace vc = mcla::gpu::view_context;
using Menu = gbuffer::MenuState;

int main() {
  int failed = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::printf("FAILED: %s\n", name); ++failed; }
  };
  const vc::Context offline{false, Menu::kNone, false};
  const vc::Context online{true, Menu::kNone, false};
  check(!vc::IsPause(1, offline) && !vc::IsPause(2, offline), "offline driving");
  check(vc::IsPause(4, {false, Menu::kPause, false}), "offline pause");
  check(vc::IsPause(4, {false, Menu::kMap, false}), "offline map");
  check(vc::IsPause(4, {false, Menu::kNone, true}), "offline garage");
  check(!vc::IsPause(4, online), "online driving");
  check(vc::IsPause(4, {true, Menu::kNone, false, true}), "legacy override restores old classification");
  check(!vc::IsPause(2, {true, Menu::kNone, false, true}), "legacy override retains play samples");
  check(vc::IsPause(4, {true, Menu::kPause, false}), "online pause");
  check(vc::IsPause(4, {true, Menu::kMap, false}), "online map or joining");
  check(vc::IsPause(4, {true, Menu::kPhoto, false}), "online photo");
  check(vc::IsPause(4, {true, Menu::kNone, true}), "online garage");
  check(vc::IsPause(4, offline), "offline 4x preserves existing rule");
  vc::Stamps stamps;
  bool found = true;
  stamps.Get(0, &found);
  check(!found, "an unstamped first frame is missing");
  stamps.Put(12, online);
  stamps.Put(13, {true, Menu::kPause, false});
  check(!vc::IsPause(4, stamps.Get(12)), "frame reads its own update, not the next");
  check(vc::IsPause(4, stamps.Get(13)), "next frame sees its own pause");
  check(vc::IsPause(4, stamps.Get(14)), "missing stamp keeps original classification");
  stamps.Put(12 + vc::kRing, online);
  check(vc::IsPause(4, stamps.Get(12)), "overwritten stamp falls back to original classification");
  stamps.Get((uint64_t(1) << 60) - 1, &found);
  check(!found, "the sentinel cannot alias a frame number");
  for (unsigned session = 0; session != 2; ++session) {
    for (unsigned menu = 0; menu != 4; ++menu) {
      for (unsigned garage = 0; garage != 2; ++garage) {
        const vc::Context value{bool(session), Menu(menu), bool(garage)};
        stamps.Put(20, value);
        const auto actual = stamps.Get(20, &found);
        check(found && actual.session == value.session && actual.menu == value.menu && actual.garage == value.garage,
              "all stamp fields round trip");
      }
    }
  }
  vc::Tracker tracker;
  check(tracker.Observe(1, true, online), "first decision is logged");
  check(!tracker.Observe(1, true, online), "a second list is not another frame");
  check(tracker.Observe(2, false, {}), "missing stamp changes the decision");
  auto counts = tracker.Take();
  check(counts.found == 1 && counts.missing == 1 && counts.online == 1 && counts.missing_after_online == 1,
        "interval counts include missing stamps after online");
  check(!tracker.Observe(3, false, {}), "unchanged decision is not logged again");
  counts = tracker.Take();
  check(counts.found == 0 && counts.missing == 1 && counts.missing_after_online == 1,
        "interval reset retains online history");
  scene_noise::Get().swaps.store(50);
  scene_noise::Get().presents.store(50);
  vc::OnHandOver(online);
  scene_noise::Get().swaps.store(51);
  vc::OnHandOver({true, Menu::kPause, false});
  vc::BeginFrame();
  check(vc::HasStamp() && !vc::IsPause(4, vc::Current()), "renderer takes frame 50, even after the next hand-over");
  vc::BeginFrame();
  check(!vc::IsPause(4, vc::Current()), "a second list keeps the same frame's stamp");
  scene_noise::Get().presents.store(51);
  vc::BeginFrame();
  check(vc::IsPause(4, vc::Current()), "the next present takes the next update's menu");
  scene_noise::Get().presents.store(52);
  vc::BeginFrame();
  check(!vc::HasStamp() && vc::IsPause(4, vc::Current()), "an unstamped present keeps the old rule");
  scene_noise::Get().swaps.store(52);
  vc::OnHandOver(offline);
  vc::BeginFrame();
  check(vc::HasStamp() && !vc::UseStampedMenu(), "offline keeps the existing menu path");
  scene_noise::Get().presents.store(53);
  scene_noise::Get().swaps.store(53);
  vc::OnHandOver(online);
  vc::BeginFrame(true);
  check(vc::HasStamp() && !vc::UseStampedMenu() && vc::IsPause(4, vc::Current()), "legacy uses old menu and sample rules");
  vc::BeginFrame(false);
  check(vc::IsPause(4, vc::Current()), "legacy setting is fixed across command lists of one frame");
  scene_noise::Get().presents.store(54);
  scene_noise::Get().swaps.store(54);
  vc::OnHandOver(online);
  vc::BeginFrame(false);
  check(!vc::IsPause(4, vc::Current()), "legacy switch changes on next frame");
  const auto gpu = std::filesystem::path(__FILE__).parent_path();
  const auto read = [](const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  const auto scene = read(gpu / "scene.cpp");
  const auto begin = scene.find("void Scene::BeginFrame(");
  const auto use = scene.find("view_context::Current()", begin);
  const auto acquire = scene.find("view_context::BeginFrame(", begin);
  check(begin != std::string::npos && acquire != std::string::npos && use != std::string::npos && acquire < use,
        "scene reads the stamp before using its context");
  const auto hook = read(gpu / "../mc_engine/hooks/frame_pacing.cpp");
  const auto handover = hook.find("REX_FUNC(rex_sub_82305B38)");
  const auto capture = hook.find("CaptureOnHandOver()", handover);
  const auto stamp = hook.find("view_context::OnHandOver(", handover);
  const auto noise = hook.find("scene_noise::OnHandOver()", handover);
  check(handover != std::string::npos && capture != std::string::npos && stamp != std::string::npos &&
        noise != std::string::npos && capture < stamp && stamp < noise,
        "handover stamps the view between capture and noise");
  std::printf("view_context_test: %d failed\n", failed);
  return failed ? 1 : 0;
}
