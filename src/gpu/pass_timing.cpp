// MCLA GPU renderer -- GPU time per pass. See pass_timing.h.

#include "pass_timing.h"

#if defined(LARECOMP_GPU_HAS_METAL)
#include "metal_pass_hitch.h"
#include "metal_query_prefix.h"
#endif

#include <algorithm>
#include <format>

#include <rex/logging/log_category.h>

#include "backend.h"
#include "device.h"
#include "metal_log_contract.h"

#if defined(LARECOMP_GPU_HAS_METAL)
namespace mcla::gpu::backend::metal {
metal_timestamp::Sample SampleTimestamp(plume::RenderDevice* device);
}
#endif

namespace mcla::gpu {

namespace {

// Enough for a measured MCLA frame (~150 boundaries) with room; a frame with
// more grows the pools (Grow) up to the ceiling.
constexpr uint32_t kInitialMarks = 256;
constexpr uint32_t kMaxMarks = 8192;
constexpr size_t kReportedLabels = 16;
constexpr size_t kPercentileSamples = 4096;
constexpr const char* kFrameStart = "(frame start)";
constexpr const char* kFrameEnd = "(frame end)";

}  // namespace

PassTiming::~PassTiming() {
  Shutdown();
}

void PassTiming::Initialize(Device& device, bool enabled) {
  if (records_labels()) {
    return;
  }
  crash_labels_ = device.crash_diagnostics();
  dred_markers_ = crash_labels_ && ActiveBackend() == Backend::kD3D12;
  if (!enabled) {
    return;
  }
  if (!backend::TimestampsSupported(device.device())) {
    REXLOG_WARN("[gpu] pass timing asked for, but {} cannot write timestamps on its graphics "
                "queue; it stays off",
                device.backend_info());
    return;
  }
  device_ = &device;
  wanted_ = kInitialMarks;
  for (uint32_t slot = 0; slot < kFramesInFlight; ++slot) {
    pools_[slot] = device.CreateQueryPool(kInitialMarks, "pass timestamps");
    if (!pools_[slot]) {
      REXLOG_ERROR("[gpu] pass timing stays off: its timestamp pools could not be made");
      for (auto& pool : pools_) {
        pool.reset();
      }
      return;
    }
    pending_[slot] = false;
    labels_[slot].clear();
    labels_[slot].reserve(kInitialMarks);
  }
  enabled_ = true;
  REXLOG_INFO("[gpu] pass timing on (mcla_gpu_pass_timing): a timestamp per pass boundary, "
              "{} per frame to start with",
              kInitialMarks);
}

void PassTiming::Shutdown() {
  for (uint32_t slot = 0; slot < kFramesInFlight; ++slot) {
    pools_[slot].reset();
    pending_[slot] = false;
    labels_[slot].clear();
  }
  enabled_ = false;
  crash_labels_ = false;
  dred_markers_ = false;
  open_ = false;
  device_ = nullptr;
}

uint16_t PassTiming::Intern(std::string_view label) {
  const auto it = ids_.find(std::string(label));
  if (it != ids_.end()) {
    return it->second;
  }
  const auto id = uint16_t(names_.size());
  names_.emplace_back(label);
  label_ns_.push_back(0);
  int32_t sample_index = -1;
  if (enabled_ && (label.starts_with("car rt ") || label.starts_with("rt ") ||
                   label == "city rt shadow" || label == "city sun denoise" ||
                   label.starts_with("rtao ") || label == "ssr rt")) {
    sample_index = int32_t(rt_samples_.size());
    rt_samples_.push_back({id, 0, std::vector<uint64_t>(std::min<uint64_t>(frames_, kPercentileSamples), 0)});
  }
  sample_indices_.push_back(sample_index);
  ids_.emplace(names_.back(), id);
  return id;
}

void PassTiming::Write(plume::RenderCommandList* list, uint16_t label) {
  std::vector<uint16_t>& labels = labels_[slot_];
  if (dred_markers_) {
    last_marker_id_ = label;
    backend::RecordCrashPass(list, names_[label]);
  }
  if (!enabled_) {
    if (labels.size() < kMaxMarks) {
      labels.push_back(label);
    }
    return;
  }
  // The pool's last query is the frame end's.
  if (labels.size() + 1 >= pools_[slot_]->getCount()) {
    ++lost_marks_;
    wanted_ = std::min(kMaxMarks, std::max(wanted_, uint32_t(pools_[slot_]->getCount()) * 2));
    if (!reported_overflow_) {
      reported_overflow_ = true;
      REXLOG_WARN("[gpu] pass timing: a frame has more than {} pass boundaries; the extra ones "
                  "are counted, not timed, and the pools grow to {} (reported once)",
                  pools_[slot_]->getCount() - 1, wanted_);
    }
    return;
  }
  list->writeTimestamp(pools_[slot_].get(), uint32_t(labels.size()));
  labels.push_back(label);
}

bool PassTiming::Grow(Device& device, uint32_t marks) {
  // The slot's last submission was waited (FrameRing) and harvested: no query
  // of its pool is in flight.
  auto pool = device.CreateQueryPool(marks, "pass timestamps");
  if (!pool) {
    REXLOG_ERROR("[gpu] pass timing: a pool of {} timestamps could not be made; the frames keep "
                 "losing marks",
                 marks);
    wanted_ = pools_[slot_]->getCount();
    return false;
  }
  pools_[slot_] = std::move(pool);
  labels_[slot_].reserve(marks);
  return true;
}

void PassTiming::Harvest(uint32_t slot) {
  if (!pending_[slot]) {
    return;
  }
  pending_[slot] = false;
  const std::vector<uint16_t>& labels = labels_[slot];
  if (!enabled_ || labels.size() < 2) {
    return;
  }
#if defined(LARECOMP_GPU_HAS_METAL)
  auto* pool = static_cast<plume::MetalQueryPool*>(pools_[slot].get());
  const bool read = device_ && !device_->IsLost() &&
                    metal_query::ReadPrefix(pool, uint32_t(labels.size()));
  const uint64_t* t = read ? pool->getResults() : nullptr;
  if (!read && device_ && !device_->IsLost()) {
    static bool warned = false;
    if (!warned) {
      warned = true;
      REXLOG_WARN("[gpu] Metal pass timestamp readback failed; frame discarded (reported once)");
    }
  }
#else
  const uint64_t* t = device_ ? device_->ReadQueryResults(pools_[slot].get()) : nullptr;
#endif
  if (!t) {
    ++discarded_;
    return;
  }
#if defined(LARECOMP_GPU_HAS_METAL)
  const auto clock_end = backend::metal::SampleTimestamp(device_->device());
  const auto report_invalid = [&](const char* reason, size_t index) {
    static uint32_t reports = 0;  // render thread only
    if (reports++ < 3) {
      REXLOG_WARN("[gpu] Metal pass timestamps discarded: {} at mark {} of {}; "
                  "clock before {}/{}, after {}/{}, first {}, last {}, mark {}",
                  reason, index, labels.size(), metal_clock_[slot].cpu, metal_clock_[slot].gpu,
                  clock_end.cpu, clock_end.gpu, t[0], t[labels.size() - 1], t[index]);
    }
  };
  const auto measured_frame = metal_timestamp::Duration(metal_clock_[slot], clock_end, t[0], t[labels.size() - 1]);
  if (!measured_frame) {
    report_invalid("frame outside calibration", labels.size() - 1);
    ++discarded_;
    return;
  }
  // Only collect details for slow frames: the console sink can block rendering.
  const bool slow_frame = metal_log_contract::ShouldDetail(*measured_frame);
  metal_pass_hitch::Passes slow_passes(slow_frame ? names_.size() : 0);
#endif
  for (size_t i = 1; i < labels.size(); ++i) {
    if (t[i] < t[i - 1]) {
      // A counter that ran backwards (a GPU clock reset, a TDR recovery).
#if defined(LARECOMP_GPU_HAS_METAL)
      report_invalid("marks out of order", i);
#endif
      ++discarded_;
      return;
    }
  }
  for (size_t i = 0; i + 1 < labels.size(); ++i) {
    uint64_t elapsed = t[i + 1] - t[i];
#if defined(LARECOMP_GPU_HAS_METAL)
    const auto ns = metal_timestamp::Duration(metal_clock_[slot], clock_end, t[i], t[i + 1]);
    if (!ns) { report_invalid("pass outside calibration", i + 1); ++discarded_; return; }
    elapsed = *ns;
    if (slow_frame) slow_passes.Add(labels[i], elapsed);
#endif
    label_ns_[labels[i]] += elapsed;
    const int32_t sample = sample_indices_[labels[i]];
    if (sample >= 0) rt_samples_[sample].frame_ns += elapsed;
    if (names_[labels[i]] == "car body shadows" && car_body_shadow_ns_.size() < 4096) {
      car_body_shadow_ns_.push_back(elapsed);
    }
  }
  uint64_t elapsed = t[labels.size() - 1] - t[0];
#if defined(LARECOMP_GPU_HAS_METAL)
  elapsed = *measured_frame;
  if (slow_frame) {
    metal_log_contract::LogPassDetail(elapsed, [&] {
      std::string detail;
      for (const size_t i : slow_passes.Top(names_.size())) {
        detail += std::format(" | {} {:.3f}ms", names_[i], double(slow_passes.Total(i)) / 1e6);
      }
      REXLOG_INFO("[gpu pass detail] frame={} GPU={:.3f}ms{}", metal_frame_[slot], double(elapsed) / 1e6, detail);
      const size_t label = slow_passes.Largest();
      REXLOG_INFO("[gpu] slow GPU frame {:.3f} ms: largest pass {} {:.3f} ms",
                  double(elapsed) / 1e6, names_[label], double(slow_passes.Total(label)) / 1e6);
      if (elapsed > 80'000'000) {
        std::string top;
        for (const size_t i : slow_passes.Top(5)) {
          top += std::format(" | {} {:.3f} ms", names_[i], double(slow_passes.Total(i)) / 1e6);
        }
        REXLOG_INFO("[gpu] slow GPU frame {:.3f} ms: top passes{}", double(elapsed) / 1e6, top);
      }
    });
  }
#endif
  frame_ns_ += elapsed;
  if (frame_samples_ns_.size() < 4096) frame_samples_ns_.push_back(elapsed);
  for (auto& pass : rt_samples_) {
    if (pass.samples.size() < kPercentileSamples) pass.samples.push_back(pass.frame_ns);
    pass.frame_ns = 0;
  }
  ++frames_;
}

void PassTiming::BeginFrame(plume::RenderCommandList* list, uint32_t slot, uint64_t frame) {
  if (!records_labels() || !list) {
    return;
  }
  Harvest(slot);
#if defined(LARECOMP_GPU_HAS_METAL)
  metal_frame_[slot] = frame;
#else
  (void)frame;
#endif
  if (device_ && device_->IsLost()) {
    return;
  }
  slot_ = slot;
  labels_[slot].clear();
  if (enabled_) {
    if (wanted_ > pools_[slot]->getCount() && device_) {
      Grow(*device_, wanted_);
    }
#if defined(LARECOMP_GPU_HAS_METAL)
    metal_clock_[slot] = backend::metal::SampleTimestamp(device_->device());
#endif
    list->resetQueryPool(pools_[slot].get(), 0, pools_[slot]->getCount());
  }
  open_ = true;
  Write(list, Intern(kFrameStart));
}

void PassTiming::Mark(plume::RenderCommandList* list, std::string_view label) {
  if (!records_labels() || !open_ || !list) {
    return;
  }
  Write(list, Intern(label));
}

void PassTiming::ResumeList(plume::RenderCommandList* list) {
  if (dred_markers_ && open_ && list) {
    backend::RecordCrashPass(list, names_[last_marker_id_]);
  }
}

void PassTiming::CompleteFrame(plume::RenderCommandList* list, uint32_t slot) {
  if (!records_labels() || !open_ || !list || slot != slot_) {
    return;
  }
  open_ = false;
  if (!enabled_) {
    Write(list, Intern(kFrameEnd));
    return;
  }
  if (dred_markers_) {
    backend::RecordCrashPass(list, kFrameEnd);
  }
  std::vector<uint16_t>& labels = labels_[slot];
  // Write reserves this one.
  list->writeTimestamp(pools_[slot].get(), uint32_t(labels.size()));
  labels.push_back(Intern(kFrameEnd));
  max_marks_ = std::max(max_marks_, uint32_t(labels.size()));
#if !defined(LARECOMP_GPU_HAS_METAL)
  for (uint32_t i = uint32_t(labels.size()); i < pools_[slot]->getCount(); ++i) {
    list->writeTimestamp(pools_[slot].get(), i);
  }
#endif
}

void PassTiming::OnSubmitted(uint32_t slot) {
  if (records_labels()) {
    pending_[slot] = true;
  }
}

std::vector<PassTiming::RecordedFrame> PassTiming::RecordedFrames() const {
  std::vector<RecordedFrame> frames;
  if (!records_labels()) {
    return frames;
  }
  // slot_ is the newest frame (begun last); the slot after it holds the oldest still in flight.
  for (uint32_t step = 1; step <= kFramesInFlight; ++step) {
    const uint32_t slot = (slot_ + step) % kFramesInFlight;
    const bool newest = slot == slot_;
    if (labels_[slot].empty() || !(pending_[slot] || newest)) {
      continue;  // never recorded, or read back already: it finished
    }
    RecordedFrame frame;
    frame.slot = slot;
    frame.open = newest && open_;
    frame.labels.reserve(labels_[slot].size());
    for (const uint16_t id : labels_[slot]) {
      frame.labels.push_back(id < names_.size() ? names_[id] : std::string("?"));
    }
    frames.push_back(std::move(frame));
  }
  return frames;
}

double PassTiming::LabelMsPerFrame(std::string_view label) const {
  if (!enabled_ || frames_ == 0) {
    return 0.0;
  }
  const auto it = ids_.find(std::string(label));
  if (it == ids_.end() || it->second >= label_ns_.size()) {
    return 0.0;
  }
  return double(label_ns_[it->second]) / double(frames_) / 1e6;
}

std::string PassTiming::TakeSummary() {
  if (!enabled_) {
    return "pass timing off";
  }
  if (frames_ == 0) {
    return "pass timing: no frame measured yet";
  }
  std::vector<uint16_t> order;
  for (uint16_t id = 0; id < label_ns_.size(); ++id) {
    if (label_ns_[id] != 0) {
      order.push_back(id);
    }
  }
  std::sort(order.begin(), order.end(),
            [&](uint16_t a, uint16_t b) { return label_ns_[a] > label_ns_[b]; });
  const double frame_ms = double(frame_ns_) / double(frames_) / 1e6;
  std::string text = std::format("pass timing over {} frames: GPU {:.3f} ms/frame, {} labels, "
                                 "up to {} marks/frame",
                                 frames_, frame_ms, order.size(), max_marks_);
  for (size_t i = 0; i < order.size() && i < kReportedLabels; ++i) {
    const double ms = double(label_ns_[order[i]]) / double(frames_) / 1e6;
    text += std::format(" | {} {:.3f} ms ({:.1f}%)", names_[order[i]], ms,
                        frame_ms > 0 ? 100.0 * ms / frame_ms : 0.0);
  }
  if (order.size() > kReportedLabels) {
    uint64_t rest = 0;
    for (size_t i = kReportedLabels; i < order.size(); ++i) {
      rest += label_ns_[order[i]];
    }
    text += std::format(" | {} more {:.3f} ms", order.size() - kReportedLabels,
                        double(rest) / double(frames_) / 1e6);
    // The resolve memory's labels among them, which compares
    // between runs however small they get, the host post's (the scene's anti-aliasing, FSR1) and the
    // occlusion's and the bounce light test's passes (ao.cpp: "ao ..." and "ssgi ..."), the car's ray tracing
    // ("car rt build", "car rt refl", "car rt ao": a few tenths of a ms that the tests compare between runs), the headlight shadow maps' ("headlight shadows") and the ray traced bounce light's
    // probe field ("gi reset", "gi weights", "gi lookup", "rt gi trace", "rt gi blend": the cost runs compare them).
    std::string memory;
    for (size_t i = kReportedLabels; i < order.size(); ++i) {
      const std::string& name = names_[order[i]];
      if (name.starts_with("resolve memory") || name == "temporal half-size scene colour" || name.starts_with("aa ") ||
          name.starts_with("fsr1 ") || name.starts_with("ao ") || name.starts_with("ssgi ") || name.starts_with("vpl ") ||
          name.starts_with("sun cascade ") || name == "sun shadow collector" || name == "car shadow map" ||
          name.starts_with("car rt") || name.starts_with("mirror ") || name.starts_with("headlight shadow") || name.starts_with("rt gi") || name.starts_with("gi ") ||
          name.starts_with("ssr ") || name.starts_with("planar ") || name.starts_with("ray regen ") ||
          name == "road reflection cars" || name == "capture road reflection" || name.starts_with("env map ") || name.starts_with("clouds ") ||
          name.starts_with("vol ") || name.starts_with("shafts ") || name == "atmosphere apply" ||
          name.starts_with("520 4x k_2_10_10_10_FLOAT@416") ||
          name == "rtao denoise" || name == "rt lights denoise" || name == "city sun denoise" || name == "tone map") {
        memory += std::format("{}{} {:.3f} ms", memory.empty() ? "" : ", ", names_[order[i]],
                              double(label_ns_[order[i]]) / double(frames_) / 1e6);
      }
    }
    if (!memory.empty()) {
      text += " (among them " + memory + ")";
    }
  }
  if (lost_marks_) {
    text += std::format(" | {} marks lost to a full pool", lost_marks_);
  }
  if (discarded_) {
    text += std::format(" | {} frames discarded", discarded_);
  }
  const auto report_percentiles = [&text](std::string_view label, std::vector<uint64_t>& values) {
    if (values.empty()) return;
    const size_t count = values.size();
    auto p95 = values.begin() + (count * 95 - 1) / 100;
    std::nth_element(values.begin(), p95, values.end());
    text += std::format(" | {} p95 {:.3f} ms ({} frames)", label, double(*p95) / 1e6, count);
    auto p50 = values.begin() + (count * 50 - 1) / 100;
    std::nth_element(values.begin(), p50, p95);
    text += std::format(" | {} p50 {:.3f} ms ({} frames)", label, double(*p50) / 1e6, count);
    values.clear();
  };
  report_percentiles("whole GPU frame", frame_samples_ns_);
  report_percentiles("car body shadows", car_body_shadow_ns_);
  for (auto& pass : rt_samples_) {
    if (!pass.samples.empty() && label_ns_[pass.label] != 0) {
      text += std::format(" | {} mean {:.4f} ms", names_[pass.label], double(label_ns_[pass.label]) / double(frames_) / 1e6);
      report_percentiles(names_[pass.label], pass.samples);
    } else {
      pass.samples.clear();
    }
  }
  std::fill(label_ns_.begin(), label_ns_.end(), 0);
  frame_ns_ = frames_ = discarded_ = lost_marks_ = 0;
  max_marks_ = 0;
  return text;
}

}  // namespace mcla::gpu
