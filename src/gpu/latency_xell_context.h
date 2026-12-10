#pragma once
#include <xell/xell_d3d12.h>
#include "latency_xell_pacing.h"
#include "latency_xell_status.h"
namespace mcla::gpu::latency {

constexpr XellReason XellStartFailureReason(xell_result_t result) {
  if (result == XELL_RESULT_ERROR_UNSUPPORTED_DEVICE) return XellReason::kDevice;
  if (result == XELL_RESULT_ERROR_UNSUPPORTED_DRIVER) return XellReason::kDriver;
  return XellReason::kFailed;
}

inline xell_result_t SetXellSleepMode(const auto& api, xell_context_handle_t context, XellMode mode) {
  xell_sleep_params_t params{};
  params.bLowLatencyMode = mode.enabled;
  params.minimumIntervalUs = mode.interval_us;
  return api.xellSetSleepMode(context, &params);
}

struct XellContextStart {
  xell_context_handle_t context = nullptr;
  xell_result_t result = XELL_RESULT_SUCCESS;
  bool mode_failed = false;
};

// Every new context starts in pass-through. Only a drained controller may enable it.
inline XellContextStart StartXellContext(const auto& api, ID3D12Device* device) {
  XellContextStart start;
  start.result = api.xellD3D12CreateContext(device, &start.context);
  if (start.result != XELL_RESULT_SUCCESS) return {nullptr, start.result, false};
  if (start.context) {
    start.result = SetXellSleepMode(api, start.context, {});
    start.mode_failed = start.result != XELL_RESULT_SUCCESS;
  }
  return start;
}
}  // namespace mcla::gpu::latency
