#include "metal_hitch_sampler.h"

#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <mach/arm/thread_status.h>
#include <dlfcn.h>

#include <array>
#include <atomic>
#include <chrono>
#include <format>
#include <string>
#include <thread>

#include <rex/logging/log_category.h>
#include "settings/generated/settings_gpu.h"

namespace mcla::gpu::metal_hitch_sampler {
namespace {
constexpr uint64_t kThresholdUs = 100000;
struct Lane {
  std::atomic<uint64_t> generation{0};
  std::atomic<uint64_t> start_us{0};
  std::atomic<uint64_t> cpu_us{0};
  std::atomic<uint64_t> frame{0};
  std::atomic<mach_port_t> port{MACH_PORT_NULL};
};
struct Sample { std::array<uint64_t, 16> pc{}; size_t count = 0; uint64_t time_us = 0; int run_state = 0; };
struct History {
  uint64_t generation = 0, frame = 0, cpu_us = 0;
  bool slow = false;
  size_t count = 0;
  std::array<Sample, 8> samples{};
};
struct State {
  Lane lanes[2];
  std::atomic<bool> running{false};
  std::thread worker;
  mach_timebase_info_data_t timebase{};
};
std::atomic<bool> g_enabled{false};
thread_local bool g_guest_active = false;
thread_local uint64_t g_guest_frame = 0;
State& Get() { static State* state = new State; return *state; }

uint64_t WallUs() {
  auto& t = Get().timebase;
  return mach_absolute_time() * t.numer / t.denom / 1000;
}
bool CpuUs(mach_port_t port, uint64_t& result, int* run_state = nullptr) {
  thread_basic_info_data_t info{};
  mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
  if (thread_info(port, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &count) != KERN_SUCCESS) return false;
  result = uint64_t(info.user_time.seconds + info.system_time.seconds) * 1000000 +
           info.user_time.microseconds + info.system_time.microseconds;
  if (run_state) *run_state = info.run_state;
  return true;
}

Sample Capture(mach_port_t port) {
  Sample sample{};
  arm_thread_state64_t state{};
  mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
  const bool resumed = WithSuspended(
      [&] { return thread_suspend(port) == KERN_SUCCESS; },
      [&] {
        if (thread_get_state(port, ARM_THREAD_STATE64, reinterpret_cast<thread_state_t>(&state), &count) == KERN_SUCCESS) {
          sample.pc[sample.count++] = arm_thread_state64_get_pc(state);
          uint64_t fp = arm_thread_state64_get_fp(state);
          while (sample.count < sample.pc.size() && fp && !(fp & 15)) {
            struct Pair { uint64_t next, ret; } pair{};
            mach_vm_size_t copied = 0;
            if (mach_vm_read_overwrite(mach_task_self(), fp, sizeof(pair),
                                       reinterpret_cast<mach_vm_address_t>(&pair), &copied) != KERN_SUCCESS || copied != sizeof(pair)) break;
            sample.pc[sample.count++] = pair.ret;
            if (pair.next <= fp || pair.next - fp > (1u << 20)) break;
            fp = pair.next;
          }
        }
      },
      [&] { return thread_resume(port) == KERN_SUCCESS; });
  // Resume before formatting, resolving names, allocating or logging anything.
  if (!resumed) sample.count = 0;
  sample.time_us = WallUs();
  return sample;
}

void Report(const char* name, uint64_t frame, uint64_t cpu, const History& history) {
  REXLOG_INFO("[hitch stack] {} frame={} cpu_us={} samples={}", name, frame, cpu, history.count);
  for (size_t i = 0; i < history.count; ++i) {
    const auto& sample = history.samples[i];
    std::string line;
    for (size_t j = 0; j < sample.count; ++j) {
      Dl_info info{};
      if (dladdr(reinterpret_cast<void*>(sample.pc[j]), &info) && info.dli_fname) {
        line += std::format(" {}+0x{:x}", info.dli_fname, sample.pc[j] - reinterpret_cast<uint64_t>(info.dli_fbase));
      } else {
        line += std::format(" 0x{:x}", sample.pc[j]);
      }
    }
    REXLOG_INFO("[hitch stack] {} frame={} sample_us={} run_state={}{}", name, frame, sample.time_us, sample.run_state, line);
  }
}

void Run() {
  History history[2];
  while (Get().running.load(std::memory_order_acquire)) {
    for (unsigned i = 0; i < 2; ++i) {
      Lane& lane = Get().lanes[i];
      const uint64_t seq = lane.generation.load(std::memory_order_acquire);
      if (seq & 1) continue;
      const uint64_t start = lane.start_us.load(std::memory_order_relaxed);
      const uint64_t base = lane.cpu_us.load(std::memory_order_relaxed);
      const uint64_t frame = lane.frame.load(std::memory_order_relaxed);
      const mach_port_t port = lane.port.load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (lane.generation.load(std::memory_order_acquire) != seq) continue;
      History& h = history[i];
      if (h.generation != seq) {
        if (h.slow && h.count) Report(i == 0 ? "render" : "guest", h.frame, h.cpu_us, h);
        h = {};
        h.generation = seq;
      }
      if (!start || port == MACH_PORT_NULL || WallUs() - start < 40000) continue;
      uint64_t cpu = 0;
      int run_state = 0;
      const uint64_t wall = WallUs() - start;
      if (!CpuUs(port, cpu, &run_state) || cpu < base || !ShouldCapture(wall, cpu - base)) continue;
      Sample sample = Capture(port);
      sample.run_state = run_state;  // Read before suspending the thread.
      if (lane.generation.load(std::memory_order_acquire) != seq) continue;
      if (sample.count) {
        if (h.count == h.samples.size()) {
          for (size_t j = 1; j < h.count; ++j) h.samples[j-1] = h.samples[j];
          --h.count;
        }
        h.samples[h.count++] = sample;
      }
      if (sample.count && (cpu - base >= kThresholdUs || wall >= kThresholdUs)) {
        h.slow = true;
        h.frame = frame;
        h.cpu_us = cpu - base;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  for (unsigned i = 0; i < 2; ++i) {
    if (history[i].slow && history[i].count)
      Report(i == 0 ? "render" : "guest", history[i].frame, history[i].cpu_us, history[i]);
  }
}

bool Begin(unsigned i, uint64_t frame) {
  State& state = Get();
  if (!state.running.load(std::memory_order_acquire)) return false;
  thread_local const mach_port_t port = mach_thread_self();
  uint64_t cpu = 0;
  if (!CpuUs(port, cpu)) return false;
  Lane& lane = state.lanes[i];
  // Wall time can include preemption; report the thread's actual CPU time too.
  if (i == 0 && lane.port.load(std::memory_order_relaxed) == port) {
    const uint64_t start = lane.start_us.load(std::memory_order_relaxed);
    const uint64_t previous_cpu = lane.cpu_us.load(std::memory_order_relaxed);
    const uint64_t now = WallUs();
    if (start && now >= start && cpu >= previous_cpu && ShouldReportFrame(now - start)) {
      REXLOG_INFO("[hitch cpu] render frame={} wall_us={} thread_cpu_us={}",
                  lane.frame.load(std::memory_order_relaxed), now - start, cpu - previous_cpu);
    }
  }
  lane.generation.fetch_add(1, std::memory_order_acq_rel);
  lane.port.store(port, std::memory_order_relaxed);
  lane.frame.store(frame, std::memory_order_relaxed);
  lane.cpu_us.store(cpu, std::memory_order_relaxed);
  lane.start_us.store(WallUs(), std::memory_order_relaxed);
  lane.generation.fetch_add(1, std::memory_order_release);
  return true;
}

__attribute__((noinline)) void PlantedBusyWait() {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  while (std::chrono::steady_clock::now() < end) std::atomic_signal_fence(std::memory_order_seq_cst);
}
__attribute__((noinline)) void PlantedSleep() {
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
}
}  // namespace

void Start() {
  if (!larecomp::settings::mcla_gpu_metal_hitch_stack.Get()) return;
  State& state = Get();
  mach_timebase_info(&state.timebase);
  state.running.store(true, std::memory_order_release);
  state.worker = std::thread(Run);
  g_enabled.store(true, std::memory_order_release);
}
void Stop() {
  if (!g_enabled.exchange(false, std::memory_order_acq_rel)) return;
  State& state = Get();
  if (!state.running.exchange(false, std::memory_order_acq_rel)) return;
  if (state.worker.joinable()) state.worker.join();
}
void RenderFrame(uint64_t frame) {
  if (!g_enabled.load(std::memory_order_relaxed)) return;
  Begin(0, frame);
  const auto n = larecomp::settings::mcla_gpu_metal_hitch_plant.Get();
  if (!Get().running.load(std::memory_order_relaxed) || n == 0) return;
  const auto period = uint64_t(n < 0 ? -int64_t(n) : int64_t(n));
  if (frame % period == 0) {
    if (n > 0) PlantedBusyWait();
    else PlantedSleep();
  }
}
void BeginGuest() {
  if (!g_guest_active && g_enabled.load(std::memory_order_relaxed)) {
    g_guest_active = Begin(1, ++g_guest_frame);
  }
}
void EndGuest() {
  if (!g_guest_active) return;
  g_guest_active = false;
  if (!g_enabled.load(std::memory_order_relaxed)) return;
  auto& lane = Get().lanes[1];
  lane.generation.fetch_add(1, std::memory_order_acq_rel);
  lane.start_us.store(0, std::memory_order_relaxed);
  lane.generation.fetch_add(1, std::memory_order_release);
}
}  // namespace mcla::gpu::metal_hitch_sampler
