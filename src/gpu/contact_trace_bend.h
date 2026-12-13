#pragma once

#include <array>

namespace mcla::gpu::contact_bend {

constexpr bool Enabled(bool legacy, bool available) { return !legacy && available; }
constexpr bool Dispatch(bool bend, bool city_rt) { return bend && !city_rt; }
enum class RecordStatus { kReady, kPending, kPipelineFailed, kMissingFeature, kMissingInput, kResources };

constexpr const char* FailureReason(RecordStatus status) {
  switch (status) {
    case RecordStatus::kPending: return "a compute pipeline is still compiling";
    case RecordStatus::kPipelineFailed: return "a compute pipeline failed";
    case RecordStatus::kMissingFeature: return "a required compute feature is unavailable";
    case RecordStatus::kMissingInput: return "the input depth or command list is unavailable";
    case RecordStatus::kResources: return "a depth image, mask, descriptor, or output slot is unavailable";
    case RecordStatus::kReady: return "ready";
  }
  return "unknown";
}

struct FrameChoice { bool use_bend; bool disable_bend; };
class FallbackTracker {
 public:
  template <typename Log>
  FrameChoice Select(bool requested, bool city_rt, RecordStatus status, Log log) {
    if (city_rt) { last_warning_ = RecordStatus::kReady; return {true, false}; }
    if (!requested) { last_warning_ = RecordStatus::kReady; return {false, false}; }
    if (status == RecordStatus::kReady) { last_warning_ = RecordStatus::kReady; return {true, false}; }
    if (status != last_warning_) { log(status); last_warning_ = status; }
    return {false, status == RecordStatus::kPipelineFailed || status == RecordStatus::kMissingFeature};
  }
 private:
  RecordStatus last_warning_ = RecordStatus::kReady;
};
constexpr unsigned Samples(unsigned height, bool ultra) {
  const unsigned high = height <= 900 ? 24u : height <= 1260 ? 30u : height <= 1800 ? 40u : 60u;
  return ultra ? (height <= 900 ? 40u : high * 2u) : high;
}
struct Tuning {
  float thickness = 0.005f;
  float threshold = 0.02f;
  float contrast = 4.0f;
  unsigned options = 0x200u;
};

// The light points toward the sun in the renderer's +Z-forward view space.
// The camera matrix uses -Z-forward row vectors and the stored depth is
// reversed from the matrix's NDC depth. A directional light has position w=0.
inline std::array<float, 4> ProjectLight(const float light[3], const double projection[4][4]) {
  const double direction[3] = {light[0], light[1], -light[2]};
  double clip[4] = {};
  for (int column = 0; column < 4; ++column) {
    for (int row = 0; row < 3; ++row) clip[column] += direction[row] * projection[row][column];
  }
  return {float(clip[0]), float(clip[1]), float(clip[3] - clip[2]), float(clip[3])};
}

}  // namespace mcla::gpu::contact_bend
