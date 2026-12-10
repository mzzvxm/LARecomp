#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <utility>

#include <xess_fg/xefg_swapchain_d3d12.h>

#include "fg_xess_submission.h"

namespace mcla::gpu {

struct XessFgSdkFrame {
  std::array<float, 16> view{}, projection{};
  std::array<float, 2> jitter{};
  std::array<uint32_t, 2> render{};
  std::array<uint32_t, 4> region{};
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* hudless = nullptr;
  ID3D12Resource* ui = nullptr;
  bool reset = true;
};

// The caller supplies resources in shader-read state and invalidates Plume's
// command-list cache after tagging. The SDK records copies into this list.
template <typename Api>
class XessFgSdkTags {
 public:
  XessFgSdkTags(Api& api, xefg_swapchain_handle_t context, ID3D12CommandList* list,
                const XessFgSdkFrame& frame, std::function<bool()> alive = {})
      : api_(api), context_(context), list_(list), frame_(frame), alive_(std::move(alive)) {}

  bool Constants(uint32_t id) {
    if (!Live() || !context_ || !list_ || !id || !frame_.depth || !frame_.motion || !frame_.hudless || !frame_.ui ||
        !frame_.render[0] || !frame_.render[1] || !frame_.region[2] || !frame_.region[3]) return false;
    xefg_swapchain_frame_constant_data_t constants{};
    std::copy(frame_.view.begin(), frame_.view.end(), constants.viewMatrix);
    std::copy(frame_.projection.begin(), frame_.projection.end(), constants.projectionMatrix);
    constants.jitterOffsetX = frame_.jitter[0];
    constants.jitterOffsetY = frame_.jitter[1];
    constants.motionVectorScaleX = constants.motionVectorScaleY = 1.0f;
    constants.resetHistory = frame_.reset;
    return Check(api_.xefgSwapChainTagFrameConstants(context_, id, &constants));
  }

  bool Resource(uint32_t id, XessFgResource resource) {
    if (!Live()) return false;
    xefg_swapchain_d3d12_resource_data_t data{};
    data.validity = XEFG_SWAPCHAIN_RV_ONLY_NOW;
    data.incomingState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    switch (resource) {
      case XessFgResource::kDepth:
        data.type = XEFG_SWAPCHAIN_RES_DEPTH; data.pResource = frame_.depth; break;
      case XessFgResource::kMotion:
        data.type = XEFG_SWAPCHAIN_RES_MOTION_VECTOR; data.pResource = frame_.motion; break;
      case XessFgResource::kHudless:
        data.type = XEFG_SWAPCHAIN_RES_HUDLESS_COLOR; data.pResource = frame_.hudless; break;
      case XessFgResource::kUi:
        data.type = XEFG_SWAPCHAIN_RES_UI; data.pResource = frame_.ui; break;
      case XessFgResource::kBackBuffer:
        data.type = XEFG_SWAPCHAIN_RES_BACKBUFFER; break;
    }
    if (resource == XessFgResource::kDepth || resource == XessFgResource::kMotion) {
      data.resourceSize = {frame_.render[0], frame_.render[1]};
    } else {
      data.resourceBase = {frame_.region[0], frame_.region[1]};
      data.resourceSize = {frame_.region[2], frame_.region[3]};
    }
    return Check(api_.xefgSwapChainD3D12TagFrameResource(context_, list_, id, &data));
  }

  bool Enable(bool enabled) { return Live() && Check(api_.xefgSwapChainSetEnabled(context_, enabled)); }
  bool PresentId(uint32_t id) { return Live() && Check(api_.xefgSwapChainSetPresentId(context_, id)); }
  xefg_swapchain_result_t last_result() const { return last_result_; }
  bool Warning() const { return warning_ != XEFG_SWAPCHAIN_RESULT_SUCCESS; }
  xefg_swapchain_result_t warning_result() const { return warning_; }

 private:
  bool Live() const { return !alive_ || alive_(); }
  bool Check(xefg_swapchain_result_t result) {
    last_result_ = result;
    if (int(result) > 0) warning_ = result;
    return int(result) >= 0;
  }
  Api& api_;
  xefg_swapchain_handle_t context_;
  ID3D12CommandList* list_;
  const XessFgSdkFrame& frame_;
  std::function<bool()> alive_;
  xefg_swapchain_result_t last_result_ = XEFG_SWAPCHAIN_RESULT_SUCCESS;
  xefg_swapchain_result_t warning_ = XEFG_SWAPCHAIN_RESULT_SUCCESS;
};

}  // namespace mcla::gpu
