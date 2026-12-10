#include "fg_xess_sdk_tags.h"

#include <cstdio>
#include <vector>

using namespace mcla::gpu;

struct FakeSdk {
  std::vector<uint32_t> ids;
  std::vector<xefg_swapchain_d3d12_resource_data_t> resources;
  xefg_swapchain_frame_constant_data_t constants{};
  xefg_swapchain_result_t result = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_result_t injected = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  int call = 0, inject_at = -1;
  std::vector<uint32_t> modes;
  xefg_swapchain_result_t Next() { return ++call == inject_at ? injected : result; }
  xefg_swapchain_result_t xefgSwapChainTagFrameConstants(
      xefg_swapchain_handle_t, uint32_t id, const xefg_swapchain_frame_constant_data_t* value) {
    ids.push_back(id);
    constants = *value;
    return Next();
  }
  xefg_swapchain_result_t xefgSwapChainD3D12TagFrameResource(
      xefg_swapchain_handle_t, ID3D12CommandList*, uint32_t id,
      const xefg_swapchain_d3d12_resource_data_t* value) {
    ids.push_back(id);
    resources.push_back(*value);
    return Next();
  }
  xefg_swapchain_result_t xefgSwapChainSetEnabled(xefg_swapchain_handle_t, uint32_t on) {
    modes.push_back(on);
    return Next();
  }
  xefg_swapchain_result_t xefgSwapChainSetPresentId(xefg_swapchain_handle_t, uint32_t id) {
    ids.push_back(id);
    return Next();
  }
};

int main() {
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::fprintf(stderr, "FAIL %s\n", name); ++failures; }
  };
  FakeSdk sdk;
  XessFgSdkFrame frame;
  frame.render = {1280, 720};
  frame.region = {0, 50, 1600, 900};
  frame.view[3] = 2.5f;
  frame.projection[8] = 3.5f;
  frame.jitter = {0.25f, -0.125f};
  frame.reset = true;
  frame.depth = reinterpret_cast<ID3D12Resource*>(1);
  frame.motion = reinterpret_cast<ID3D12Resource*>(2);
  frame.hudless = reinterpret_cast<ID3D12Resource*>(3);
  frame.ui = reinterpret_cast<ID3D12Resource*>(4);
  XessFgSdkTags tags(sdk, reinterpret_cast<xefg_swapchain_handle_t>(1),
                     reinterpret_cast<ID3D12CommandList*>(2), frame);
  XessFgSubmission submission;
  const latency::FrameId id{17, 2, 45};
  check(submission.Prepare(id, true, tags), "SDK tags accept a complete frame");
  check(submission.BeforePresent(id, true, tags), "SDK receives matching present ID");
  check(sdk.ids == std::vector<uint32_t>({17, 17, 17, 17, 17, 17, 17}), "SDK IDs agree");
  check(sdk.constants.viewMatrix[3] == 2.5f && sdk.constants.projectionMatrix[8] == 3.5f,
        "row-major camera matrices retained");
  check(sdk.constants.jitterOffsetX == 0.25f && sdk.constants.jitterOffsetY == -0.125f &&
        sdk.constants.motionVectorScaleX == 1.0f && sdk.constants.motionVectorScaleY == 1.0f &&
        sdk.constants.resetHistory == 1 && sdk.constants.frameRenderTime == 0.0f,
        "jitter, pixel vectors and reset retained");
  check(sdk.resources.size() == 5, "all SDK resources tagged");
  if (sdk.resources.size() == 5) {
    const auto& depth = sdk.resources[0];
    const auto& ui = sdk.resources[3];
    const auto& back = sdk.resources[4];
    check(depth.type == XEFG_SWAPCHAIN_RES_DEPTH && depth.pResource == frame.depth &&
          depth.resourceSize.x == 1280 && depth.resourceSize.y == 720, "depth region");
    check(sdk.resources[1].type == XEFG_SWAPCHAIN_RES_MOTION_VECTOR &&
          sdk.resources[1].pResource == frame.motion && sdk.resources[1].resourceSize.x == 1280 &&
          sdk.resources[1].resourceSize.y == 720, "motion region");
    check(sdk.resources[2].type == XEFG_SWAPCHAIN_RES_HUDLESS_COLOR &&
          sdk.resources[2].pResource == frame.hudless && sdk.resources[2].resourceBase.y == 50 &&
          sdk.resources[2].resourceSize.x == 1600 && sdk.resources[2].resourceSize.y == 900,
          "fitted HUD-less region");
    check(ui.type == XEFG_SWAPCHAIN_RES_UI && ui.pResource == frame.ui && ui.resourceBase.y == 50 &&
          ui.resourceSize.x == 1600 && ui.resourceSize.y == 900, "fitted UI region");
    check(back.type == XEFG_SWAPCHAIN_RES_BACKBUFFER && back.pResource == nullptr &&
          back.resourceBase.y == 50 && back.resourceSize.y == 900, "matching back buffer region");
    for (size_t i = 0; i < 4; ++i) {
      check(sdk.resources[i].validity == XEFG_SWAPCHAIN_RV_ONLY_NOW &&
            sdk.resources[i].incomingState == D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            "resources copied from shader-read state");
    }
  }
  FakeSdk missing_sdk;
  auto missing = frame;
  missing.motion = nullptr;
  XessFgSdkTags missing_tags(missing_sdk, reinterpret_cast<xefg_swapchain_handle_t>(1),
                             reinterpret_cast<ID3D12CommandList*>(2), missing);
  XessFgSubmission missing_submission;
  check(!missing_submission.Prepare(id, true, missing_tags) && missing_sdk.ids.empty(),
        "missing native input makes no SDK call");
  FakeSdk failed_sdk;
  failed_sdk.result = XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT;
  XessFgSdkTags failed_tags(failed_sdk, reinterpret_cast<xefg_swapchain_handle_t>(1),
                            reinterpret_cast<ID3D12CommandList*>(2), frame);
  XessFgSubmission failed_submission;
  check(!failed_submission.Prepare(id, true, failed_tags) &&
        failed_tags.last_result() == XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT,
        "SDK refusal preserves its result");
  FakeSdk removed_sdk;
  int alive_checks = 0;
  XessFgSdkTags removed_tags(removed_sdk, reinterpret_cast<xefg_swapchain_handle_t>(1),
                             reinterpret_cast<ID3D12CommandList*>(2), frame,
                             [&] { return ++alive_checks < 3; });
  XessFgSubmission removed_submission;
  check(!removed_submission.Prepare(id, true, removed_tags) && removed_sdk.ids.size() == 2,
        "device loss between tags prevents every later SDK call");
  for (auto warning : {XEFG_SWAPCHAIN_RESULT_WARNING_OLD_DRIVER,
                       XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES,
                       XEFG_SWAPCHAIN_RESULT_WARNING_FRAMES_ID_MISMATCH,
                       XEFG_SWAPCHAIN_RESULT_WARNING_MISSING_PRESENT_STATUS,
                       XEFG_SWAPCHAIN_RESULT_WARNING_RESOURCE_SIZES_MISMATCH}) {
    for (int where : {1, 2, 7, 8}) {
      FakeSdk warned;
      warned.inject_at = where;
      warned.injected = warning;
      XessFgSubmission s;
      XessFgSdkTags t(warned, reinterpret_cast<xefg_swapchain_handle_t>(1),
                      reinterpret_cast<ID3D12CommandList*>(2), frame);
      const bool prepared = s.Prepare(id, true, t);
      const bool generated = prepared && s.BeforePresent(id, true, t);
      check(!generated && !s.failed() && !s.enabled() && t.warning_result() == warning,
            "an SDK warning renders plainly without latching a failure");
      warned.inject_at = -1;
      XessFgSdkTags retry(warned, reinterpret_cast<xefg_swapchain_handle_t>(1),
                          reinterpret_cast<ID3D12CommandList*>(2), frame);
      check(s.Prepare(id, true, retry) && s.BeforePresent(id, true, retry),
            "generation resumes on the next healthy frame");
    }
  }
  std::printf("XeSS FG SDK tags: %d failure(s)\n", failures);
  return failures != 0;
}
