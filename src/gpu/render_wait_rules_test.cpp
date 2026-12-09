#include "render_wait_rules.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <future>
#include <limits>
#include <new>
#include <semaphore>
#include <system_error>
#include <utility>

#include <rex/xenos/format.h>

#include "mc_engine/core/threading.h"
#include "os/cpu_affinity_rules.h"
#include "texture_decode.h"
#include "texture_decode_pool_start.h"

namespace mcla::gpu {

struct DecodePoolStartTest {
  template <typename CreateWorker>
  static void Start(DecodePool& pool, uint32_t threads, CreateWorker&& create_worker) {
    pool.StartWorkers(threads, std::forward<CreateWorker>(create_worker));
  }

  static size_t Capacity(const DecodePool& pool) { return pool.workers_.capacity(); }

  static bool Empty(DecodePool& pool) {
    std::lock_guard lock(pool.mutex_);
    return pool.queue_.empty() && pool.queued_ == 0 && pool.submitted_.empty() &&
           pool.held_bytes() == 0;
  }

  static bool Stopped(DecodePool& pool) {
    std::lock_guard lock(pool.mutex_);
    return pool.stop_;
  }
};

}  // namespace mcla::gpu

namespace {

int checks = 0;
int failures = 0;

void Check(bool condition, const char* what) {
  ++checks;
  if (!condition) {
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what);
  }
}

void CheckMask(unsigned requested, uint64_t allowed, uint64_t expected, unsigned expected_count) {
  uint64_t selected = 0;
  const unsigned count = larecomp::os::SelectFirstLogicalProcessors(
      requested, std::numeric_limits<uint64_t>::digits,
      [&](unsigned cpu) { return (allowed & (uint64_t{1} << cpu)) != 0; },
      [&](unsigned cpu) { selected |= uint64_t{1} << cpu; });
  Check(selected == expected, "selected the first eligible processors");
  Check(count == expected_count, "reported the effective processor count");
}

using mcla::gpu::DecodeJob;
using mcla::gpu::DecodePool;
using mcla::gpu::DecodePoolStartTest;
namespace texture_decode = mcla::gpu::texture_decode;

constexpr uint32_t kDecodeWorkers = 3;

struct WorkerStarts {
  void Start(DecodePool& pool, uint32_t count, uint32_t refuse = kDecodeWorkers,
             bool allocation_failure = false) {
    DecodePoolStartTest::Start(pool, count, [&](uint32_t index, auto run) {
      Check(index == attempts++, "attempt each worker index once in order");
      Check(DecodePoolStartTest::Capacity(pool) >= count, "reserve ownership before spawning");
      if (index == refuse) {
        live_at_refusal = live.load();
        ++refusals;
        if (allocation_failure) throw std::bad_alloc();
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
      }
      std::thread worker([&, index, run = std::move(run)] {
        ++entered[index];
        ++live;
        ready.release();
        run();
        --live;
        ++exited[index];
      });
      ready.acquire();
      return worker;
    });
  }

  void CheckExited(uint32_t count) const {
    Check(live == 0, "all started workers have exited");
    for (uint32_t i = 0; i < kDecodeWorkers; ++i) {
      const uint32_t expected = i < count ? 1 : 0;
      Check(entered[i] == expected && exited[i] == expected,
            "each created worker entered and exited exactly once");
    }
  }

  std::binary_semaphore ready{0};
  std::array<std::atomic_uint32_t, kDecodeWorkers> entered{};
  std::array<std::atomic_uint32_t, kDecodeWorkers> exited{};
  std::atomic_uint32_t live{0};
  uint32_t attempts = 0;
  uint32_t refusals = 0;
  uint32_t live_at_refusal = 0;
};

using DecodeBytes = std::array<uint8_t, 12>;
constexpr DecodeBytes kSource{1, 2, 3, 4, 91, 92, 5, 6, 7, 8, 93, 94};
constexpr DecodeBytes kExpected{2, 1, 4, 3, 0xff, 0xff, 6, 5, 8, 7, 0xff, 0xff};

class TestDecodeJob final : public DecodeJob {
 public:
  void Hold(DecodePool& pool) { HoldBytes(pool, bytes.size()); }

  DecodeBytes bytes{};
  std::promise<void> decoded;
  bool complete = false;
  std::thread::id decoder;

 protected:
  void Run() override {
    decoder = std::this_thread::get_id();
    texture_decode::Request request;
    request.source = {kSource.data(), kSource.size(), 6, 2, 0, 0, false,
                      uint32_t(rex::xenos::Endian::k8in16)};
    request.width_blocks = 2;
    request.height_blocks = 2;
    bytes.fill(0xff);
    complete = texture_decode::Decode(request, bytes.data(), 6);
    decoded.set_value();
  }
};

DecodeBytes DecodeInline(DecodePool& pool) {
  auto job = std::make_shared<TestDecodeJob>();
  pool.Submit(job);
  Check(DecodePoolStartTest::Empty(pool), "zero workers leave submitted work unqueued");
  Check(pool.Finish(*job) && job->complete, "inline decoding finishes successfully");
  Check(job->decoder == std::this_thread::get_id(), "inline job runs on the calling thread");
  Check(pool.TakeRanOnWorkers() == 0, "no worker ran the inline job");
  return job->bytes;
}

void CheckWorkerStartFallback(const DecodeBytes& control, uint32_t refuse, bool allocation_failure) {
  WorkerStarts partial;
  WorkerStarts retry;
  DecodePool pool;
  try {
    partial.Start(pool, kDecodeWorkers, refuse, allocation_failure);
  } catch (const std::exception&) {
    Check(false, "startup refusal must not escape");
    return;
  }
  Check(partial.attempts == refuse + 1 && partial.refusals == 1,
        "stop creating workers at the first refusal");
  Check(partial.live_at_refusal == refuse, "the preceding workers were live when creation failed");
  Check(!pool.running() && pool.threads() == 0, "the fallback publishes zero workers");
  Check(DecodePoolStartTest::Stopped(pool), "a refusal takes the normal shutdown path");
  partial.CheckExited(refuse);
  if (pool.running()) return;
  pool.Start(0);
  Check(DecodePoolStartTest::Stopped(pool), "explicit zero leaves the stopped pool idle");
  Check(DecodeInline(pool) == control, "fallback bytes match explicit zero-worker decoding");

  retry.Start(pool, kDecodeWorkers);
  Check(pool.running() && pool.threads() == kDecodeWorkers && retry.live == kDecodeWorkers,
        "retry owns exactly the requested live workers");
  retry.Start(pool, kDecodeWorkers);
  Check(retry.attempts == kDecodeWorkers, "a second Start cannot add workers to a running pool");
  auto job = std::make_shared<TestDecodeJob>();
  auto decoded = job->decoded.get_future();
  job->Hold(pool);
  pool.Submit(job);
  Check(pool.held_bytes() == job->bytes.size(), "the restarted pool accounts for job memory");
  Check(decoded.wait_for(std::chrono::seconds(3)) == std::future_status::ready,
        "a restarted worker takes queued work");
  Check(pool.Finish(*job) && job->complete && job->decoder != std::this_thread::get_id(),
        "the restarted pool delivers a worker result");
  Check(job->bytes == control, "restarted worker bytes match explicit zero workers");
  job.reset();
  pool.Stop();
  Check(!pool.running() && pool.threads() == 0 && DecodePoolStartTest::Empty(pool),
        "shutdown leaves no worker, queued job or held bytes");
  Check(pool.TakeRanOnWorkers() == 1, "exactly one worker completed the queued job");
  retry.CheckExited(kDecodeWorkers);
  pool.Stop();
  retry.CheckExited(kDecodeWorkers);
}

}  // namespace

int main() {
  using mcla::gpu::render_wait::ComposedPresentCeiling;
  using mcla::gpu::render_wait::ComposedPresentDue;
  using mcla::gpu::render_wait::LimitRenderRateForPresents;
  using mcla::gpu::render_wait::MayUseComposedCopy;
  using mcla::gpu::render_wait::ShouldSpin;
  Check(ShouldSpin("spin"), "explicit spin restores the legacy wait");
  Check(!ShouldSpin("wait"), "explicit wait blocks");
  Check(!ShouldSpin("auto"), "auto blocks on every CPU");
  Check(!ShouldSpin(""), "empty mode blocks");
  Check(!ShouldSpin("SPIN"), "unexpected case blocks");
  Check(!ShouldSpin("spinwait"), "a prefix match is insufficient");

  Check(MayUseComposedCopy(true, true, 0x10DE), "Windows NVIDIA Vulkan may use the DWM copy path");
  Check(!MayUseComposedCopy(false, true, 0x10DE), "Linux NVIDIA Vulkan is unaffected");
  Check(!MayUseComposedCopy(true, false, 0x10DE), "Windows NVIDIA D3D12 is unaffected");
  Check(!MayUseComposedCopy(true, true, 0x1002), "Windows AMD Vulkan is unaffected");
  Check(!MayUseComposedCopy(true, true, 0x8086), "Windows Intel Vulkan is unaffected");
  Check(!MayUseComposedCopy(true, true, 0), "an unknown adapter is unaffected");
  Check(ComposedPresentCeiling(true, true, 240) == 0, "exclusive fullscreen is exempt");
  Check(ComposedPresentCeiling(false, false, 240) == 0, "the debug switch disables the ceiling");
  Check(ComposedPresentCeiling(false, true, 0) == 60, "missing refresh uses a 60 FPS fallback");
  Check(ComposedPresentCeiling(false, true, 1) == 60, "default refresh sentinel uses the fallback");
  Check(ComposedPresentCeiling(false, true, 60) == 60, "a 60 Hz display uses 60 FPS");
  Check(ComposedPresentCeiling(false, true, 75) == 75, "a 75 Hz display uses 75 FPS");
  Check(ComposedPresentCeiling(false, true, 120) == 120, "a 120 Hz display uses 120 FPS");
  Check(ComposedPresentCeiling(false, true, 240) == 120, "a 240 Hz display uses the safety ceiling");
  Check(LimitRenderRateForPresents(0, 0, 1) == 0, "uncapped stays uncapped outside the policy");
  Check(LimitRenderRateForPresents(144, 0, 1) == 144, "player cap is unchanged outside the policy");
  Check(LimitRenderRateForPresents(0, 120, 1) == 120, "uncapped uses the composed ceiling");
  Check(LimitRenderRateForPresents(60, 120, 1) == 60, "lower player cap wins");
  Check(LimitRenderRateForPresents(144, 120, 1) == 120, "composed ceiling wins over a higher cap");
  Check(LimitRenderRateForPresents(120, 120, 1) == 120, "a matching player cap stays the same");
  Check(LimitRenderRateForPresents(0, 75, 2) == 37, "two presents per frame round the render cap down");
  Check(LimitRenderRateForPresents(0, 120, 4) == 30, "four presents per frame use one quarter of the ceiling");
  Check(LimitRenderRateForPresents(20, 120, 4) == 20, "a lower frame generation cap still wins");
  Check(LimitRenderRateForPresents(0, 120, 0) == 120, "a missing multiplier counts one present");
  Check(LimitRenderRateForPresents(0, 60, 61) == 1, "rounding cannot make the limit uncapped");
  Check(ComposedPresentDue(0, 10000000, 120) == 0, "first present has no hold");
  Check(ComposedPresentDue(10000000, 10000000, 0) == 0, "disabled policy has no hold");
  Check(ComposedPresentDue(10000000, 10000000, 120) == 10083334,
        "the next present is spaced from the actual call, rounded up to a whole tick");

  CheckMask(0, 0xffff, 0, 0);
  CheckMask(6, 0xffff, 0x003f, 6);
  CheckMask(8, 0xffff, 0x00ff, 8);
  CheckMask(8, 0x5034, 0x5034, 5);
  CheckMask(3, 0x5034, 0x0034, 3);
  CheckMask(8, 0, 0, 0);
  CheckMask(2, (uint64_t{1} << 63) | 4, (uint64_t{1} << 63) | 4, 2);

  // Linux CPU IDs need not fit in a 64-bit Windows affinity mask.
  unsigned selected[2]{};
  unsigned next = 0;
  const unsigned count = larecomp::os::SelectFirstLogicalProcessors(
      2, 1024, [](unsigned cpu) { return cpu == 2 || cpu == 500 || cpu == 1023; },
      [&](unsigned cpu) {
        if (next < 2) selected[next] = cpu;
        ++next;
      });
  Check(count == 2 && next == 2, "limited a sparse Linux mask to two processors");
  Check(selected[0] == 2 && selected[1] == 500, "selected high-numbered Linux CPUs in order");

  DecodePool inline_pool;
  inline_pool.Start(0);
  Check(!inline_pool.running() && inline_pool.threads() == 0, "explicit zero creates no workers");
  const DecodeBytes inline_control = DecodeInline(inline_pool);
  Check(inline_control == kExpected, "inline decode swaps bytes and preserves row padding");
  for (uint32_t repeat = 0; repeat < 2; ++repeat) {
    for (uint32_t refuse = 0; refuse < kDecodeWorkers; ++refuse) {
      CheckWorkerStartFallback(inline_control, refuse, false);
    }
  }
  CheckWorkerStartFallback(inline_control, 1, true);
  unsigned usable = mc::UsableLogicalProcessors();
  if (usable == 0) usable = std::thread::hardware_concurrency();
  const uint32_t automatic = DecodePool::AutoThreads();
  Check(automatic == (usable >= 12 ? 3 : usable / 4), "automatic sizing follows usable processors");
  inline_pool.Start(kDecodeWorkers);
  Check(inline_pool.running() && inline_pool.threads() == kDecodeWorkers,
        "ordinary startup owns the requested number of workers");
  inline_pool.Stop();
  Check(!inline_pool.running() && DecodePoolStartTest::Empty(inline_pool),
        "ordinary startup shuts down with an empty pool");
  std::printf("decode worker fixture: %u usable processors, %u automatic workers\n", usable,
              automatic);

  std::printf("%d checks, %d failures\n", checks, failures);
  return failures != 0;
}
