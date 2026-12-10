#include <cstdio>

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
  stamps.Put(12 + vc::kRing, {true, Menu::kMap, false});
  check(vc::IsPause(4, stamps.Get(12)), "overwritten stamp falls back to original classification");
  stamps.Get((uint64_t(1) << 60) - 1, &found);
  check(!found, "the sentinel cannot alias a frame number");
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
  std::printf("view_context_test: %d failed\n", failed);
  return failed ? 1 : 0;
}
