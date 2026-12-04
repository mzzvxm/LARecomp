// MCLA GPU renderer -- the response to the video memory budget. See
// vram_budget.h.

#include "vram_budget.h"
#include "performance_card.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <span>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include "device.h"
#include "edram.h"
#include "process_memory.h"
#include "resolve.h"
#include "resolve_memory.h"
#include "textures.h"

namespace mcla::gpu {

namespace {

constexpr double kMiB = 1.0 / (1024.0 * 1024.0);
using vram_warning::Change;
using vram_warning::Setting;
std::atomic<Setting> g_warning_setting{Setting::kNone};

}  // namespace

std::string_view vram_warning::CurrentHint() {
  return kLabels[Index(g_warning_setting.load(std::memory_order_relaxed))].hint;
}

void VideoMemoryBudget::Initialize(Device& device, TextureCache& textures, ResolveCache& resolve,
                                   ResolveMemory& resolve_memory, EdramTargets& edram) {
  device_ = &device;
  textures_ = &textures;
  resolve_ = &resolve;
  resolve_memory_ = &resolve_memory;
  edram_ = &edram;
  next_check_ = device.frame() + kCheckFrames;
  last_log_ = device.frame();
  next_use_log_ = 0;
  short_ = false;
  warning_ = {};
  g_warning_setting.store(Setting::kNone, std::memory_order_relaxed);
  window_ = Window{};
  last_check_time_ = std::chrono::steady_clock::now();
  last_check_frame_ = device.frame();
  frames_per_second_ = 0.0;
  lazy_checks_ = 0;
}

void VideoMemoryBudget::Shutdown() {
  g_warning_setting.store(Setting::kNone, std::memory_order_relaxed);
  device_ = nullptr;
  textures_ = nullptr;
  resolve_ = nullptr;
  resolve_memory_ = nullptr;
  edram_ = nullptr;
  holders_.clear();
  window_ = Window{};
}

void VideoMemoryBudget::AddHolder(const char* name, std::function<uint64_t()> bytes,
                                  Setting setting) {
  holders_.push_back({name, std::move(bytes), setting});
}

std::string VideoMemoryBudget::HoldersText() const {
  std::string text;
  for (const Holder& holder : holders_) {
    const uint64_t bytes = holder.bytes ? holder.bytes() : 0;
    if (bytes != 0) {
      text += std::format("{}{} {:.0f} MiB", text.empty() ? "" : ", ", holder.name,
                          double(bytes) * kMiB);
    }
  }
  return text.empty() ? text : " | renderer allocations (MiB): " + text;
}

backend::VideoMemory VideoMemoryBudget::Sample() {
  return device_->QueryVideoMemory();
}

void VideoMemoryBudget::UpdateWarning(const backend::VideoMemory& memory, uint64_t failed) {
  const Change change = warning_.Sample(memory.used, memory.budget, failed != 0);
  if (change == Change::kNone) return;
  if (change == Change::kClear) {
    g_warning_setting.store(Setting::kNone, std::memory_order_relaxed);
    return;
  }

  vram_warning::SettingBytes bytes{};
  if (edram_ && resolve_) {
    bytes[vram_warning::Index(Setting::kRenderSize)] = edram_->HeldBytes() + resolve_->HeldBytes();
  }
  for (const Holder& holder : holders_) {
    if (holder.setting != Setting::kNone && holder.bytes) {
      bytes[vram_warning::Index(holder.setting)] += holder.bytes();
    }
  }
  const auto costs = vram_warning::Rank(bytes);
  // CHECK: trigger and clear the warning in Graphics and in the launcher on both backends.
  g_warning_setting.store(costs.front().setting, std::memory_order_relaxed);

  std::string settings;
  for (const auto& cost : std::span(costs).first<3>()) {
    if (cost.bytes == 0) break;
    settings += std::format("{}{} ({:.1f} MiB)", settings.empty() ? "" : ", ",
                            vram_warning::kLabels[vram_warning::Index(cost.setting)].full,
                            double(cost.bytes) * kMiB);
  }
  if (settings.empty()) settings = "Render Scale / MSAA";

  const std::string usage = memory.budget
      ? std::format("{} of {} MiB in use", memory.used >> 20, memory.budget >> 20)
      : "adapter budget unavailable";
  const std::string failure = failed ? std::format(", allocation of {:.1f} MiB failed",
                                                   double(failed) * kMiB) : "";
  REXLOG_WARN("[gpu] video memory pressure: {}{}. Review settings with large video memory costs: {}",
              usage, failure, settings);
}

void VideoMemoryBudget::BeginFrame() {
  if (!device_) {
    return;
  }
  const uint64_t frame = device_->frame();
  // The diagnostic that says what the rest of the process holds (off by default).
  ProcessMemoryTick(frame);
  if (frame < next_check_) {
    return;
  }
  next_check_ = frame + kCheckFrames;

  NoteFrameRate(frame);
  const backend::VideoMemory memory = Sample();
  if (const auto session = performance::ActiveSession()) {
    performance::Publish(session, performance::VideoMemory{memory.used, memory.budget});
  }
  const uint64_t failed = device_->TakeFailedBytes();
  UpdateWarning(memory, failed);
  LogUse(memory, frame);
  window_.skipped += device_->TakeSkipped();
  ++window_.checks;

  uint64_t need = 0;
  if (memory.budget != 0 && memory.used * 100 >= memory.budget * kHighPercent) {
    need = memory.used - memory.budget * kTargetPercent / 100;
  }
  if (failed != 0) {
    // A creation did not fit: room for it, and for the retry to land.
    need = std::max(need, failed + kFailureMargin);
    ++window_.failures;
  }
  if (need == 0) {
    short_ = false;
    ReleaseIdleTargets();
    if (window_.any() && frame >= last_log_ + kLogFrames) {
      LogReleased(memory);
    }
    return;
  }
  ++window_.short_checks;
  if (!short_) {
    short_ = true;
    // A shortage that comes and goes is logged once per window, not every time.
    if (last_onset_ == 0 || frame >= last_onset_ + kLogFrames) {
      last_onset_ = frame;
      if (memory.budget != 0) {
        REXLOG_INFO("[gpu] video memory: short, {} of {} MiB in use ({}%){}; unused resources "
                    "are released, the longest idle first{}",
                    memory.used >> 20, memory.budget >> 20, memory.used * 100 / memory.budget,
                    failed ? std::format(", a creation of {} MiB failed", failed >> 20)
                           : std::string(),
                    HoldersText());
      } else {
        REXLOG_INFO("[gpu] video memory: short, a creation of {} MiB failed (the adapter reports "
                    "no budget); unused resources are released, the longest idle first{}",
                    failed >> 20, HoldersText());
      }
    }
  }
  Trim(need);
  if (window_.any() && frame >= last_log_ + kLogFrames) {
    LogReleased(memory);
  }
}

void VideoMemoryBudget::NoteFrameRate(uint64_t frame) {
  const auto now = std::chrono::steady_clock::now();
  if (last_check_frame_ != 0 && frame > last_check_frame_) {
    const double seconds = std::chrono::duration<double>(now - last_check_time_).count();
    if (seconds > 0.0) {
      const double fps = double(frame - last_check_frame_) / seconds;
      // A pause (a minimised window, a stall) reads as a very low rate: the
      // minimum number of frames covers it.
      frames_per_second_ = frames_per_second_ == 0.0 ? fps : frames_per_second_ * 0.8 + fps * 0.2;
    }
  }
  last_check_time_ = now;
  last_check_frame_ = frame;
}

void VideoMemoryBudget::ReleaseIdleTargets() {
  if (++lazy_checks_ < kLazyEveryChecks) {
    return;
  }
  lazy_checks_ = 0;
  const uint64_t idle = std::max<uint64_t>(
      kLazyMinIdleFrames, uint64_t(frames_per_second_ * kLazyIdleSeconds));
  const TrimResult released = edram_->Trim(idle, UINT64_MAX, kMaxItems);
  if (released.items == 0) {
    return;
  }
  REXLOG_INFO("[gpu] video memory: released {} EDRAM targets ({:.1f} MiB) that nothing used for "
              "{} frames (about {:.0f} s), with no shortage; each is made again, cleared, when its "
              "identity is next used | held now: EDRAM targets {:.0f} MiB",
              released.items, double(released.bytes) * kMiB, idle,
              frames_per_second_ > 0.0 ? double(idle) / frames_per_second_ : 0.0,
              double(edram_->HeldBytes()) * kMiB);
}

uint64_t VideoMemoryBudget::Trim(uint64_t need) {
  uint64_t released = 0;
  const auto add = [&released](TrimResult& total, const TrimResult& part) {
    total.items += part.items;
    total.bytes += part.bytes;
    released += part.bytes;
  };
  for (const uint64_t idle : kIdleBands) {
    // What is made again cheapest first: a product or a target comes back empty
    // (a clear), a decoded texture from the pool by one pass, a guest texture
    // from guest memory by the CPU.
    if (released < need) {
      add(window_.products, resolve_->Trim(idle, need - released, kMaxItems));
    }
    if (released < need) {
      add(window_.targets, edram_->Trim(idle, need - released, kMaxItems));
    }
    if (released < need) {
      add(window_.decoded, resolve_memory_->Trim(idle, need - released, kMaxItems));
    }
    if (released < need) {
      add(window_.textures, textures_->Trim(idle, need - released, kMaxItems));
    }
    if (released >= need) {
      break;
    }
  }
  return released;
}

void VideoMemoryBudget::LogUse(const backend::VideoMemory& memory, uint64_t frame) {
  const uint32_t every = larecomp::settings::mcla_gpu_vram_log.Get();
  if (every == 0 || frame < next_use_log_) {
    return;
  }
  next_use_log_ = frame + every;
  const std::string used = memory.used != 0 ? std::format("{} MiB in use", memory.used >> 20)
                                            : std::string("use not reported");
  const std::string budget =
      memory.budget != 0
          ? std::format("budget {} MiB ({}% used)", memory.budget >> 20,
                        memory.used * 100 / memory.budget)
          : std::string("no budget reported");
  REXLOG_INFO(
      "[gpu] video memory (frame {}): {}, {} | held by the caches: textures {:.0f}, resolve "
      "products {:.0f}, EDRAM targets {:.0f}, resolve memory {:.0f} MiB{} | {}",
      frame, used, budget, double(textures_->HeldBytes()) * kMiB,
      double(resolve_->HeldBytes()) * kMiB, double(edram_->HeldBytes()) * kMiB,
      double(resolve_memory_->HeldBytes()) * kMiB, HoldersText(),
      !vram_warning::CurrentHint().empty() ? "video memory warning active"
                                          : short_ ? "short at the last check" : "no pressure warning");
}

void VideoMemoryBudget::LogReleased(const backend::VideoMemory& memory) {
  const Window& w = window_;
  const uint64_t frame = device_->frame();
  REXLOG_INFO(
      "[gpu] video memory: in the last {} frames released {} resolve products ({:.1f} MiB), {} "
      "EDRAM targets ({:.1f} MiB), {} decoded textures ({:.1f} MiB) and {} textures ({:.1f} MiB), "
      "each idle for at least {} frames | {} of {} MiB in use at the last check | held now: "
      "textures {:.0f}, products {:.0f}, EDRAM targets {:.0f}, resolve memory {:.0f} MiB | {} "
      "checks, {} short ({} by a failed creation), {} creations not retried{}",
      frame - last_log_, w.products.items, double(w.products.bytes) * kMiB, w.targets.items,
      double(w.targets.bytes) * kMiB, w.decoded.items, double(w.decoded.bytes) * kMiB,
      w.textures.items, double(w.textures.bytes) * kMiB, kIdleBands[2], memory.used >> 20,
      memory.budget >> 20, double(textures_->HeldBytes()) * kMiB,
      double(resolve_->HeldBytes()) * kMiB, double(edram_->HeldBytes()) * kMiB,
      double(resolve_memory_->HeldBytes()) * kMiB, w.checks, w.short_checks, w.failures,
      w.skipped, HoldersText());
  window_ = Window{};
  last_log_ = frame;
}

}  // namespace mcla::gpu
