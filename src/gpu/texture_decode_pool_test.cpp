// Runs the actual pool with synthetic decodes and substitutes only the SDK settings and thread
// setup. The observations control interleavings and count explicit completion operations.
#include "texture_decode_pool.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string_view>
#include "os/thread_priority.h"
#ifdef LARECOMP_DECODE_POOL_TEST_NO_ATOMIC_WAIT
#undef __cpp_lib_atomic_wait
#endif
namespace mc {
unsigned UsableLogicalProcessors() { return 6; }
}  // namespace mc
namespace rex::platform {
void SetCurrentThreadName(std::string_view) {}
}  // namespace rex::platform
namespace larecomp::os {
std::string_view ThreadNameFor(std::string_view name) { return name; }
ThreadResult SetCurrentThreadIntent(ThreadIntent, Lowering) { return {}; }
}  // namespace larecomp::os
namespace larecomp::settings {
struct WakeSetting {
  std::atomic<bool> enabled{true};
  bool Get() const { return enabled.load(std::memory_order_relaxed); }
} mcla_gpu_texture_decode_job_wake;
struct WaitSetting {
  std::string_view mode = "auto";
  std::string_view Get() const { return mode; }
} render_wait_mode;
}  // namespace larecomp::settings
namespace mcla::gpu {
namespace {
enum Observation {
  kCompletionLock, kPoolBroadcast, kTargetedCvNotify, kJobNotify, kCvWait, kJobWait,
  kRegister, kCvAttached, kReleaseStore, kReleaseExchange, kWorkerDone, kSpin, kStop, kCount,
};
std::array<std::atomic<unsigned>, kCount> observations{};
std::function<void(Observation, const DecodeJob*)> on_observation;
void Observe(Observation event, const DecodeJob* job) {
  observations[event].fetch_add(1, std::memory_order_relaxed);
  if (on_observation) on_observation(event, job);
}
}  // namespace
}  // namespace mcla::gpu
#define LARECOMP_DECODE_POOL_TEST
#define DECODE_POOL_OBSERVE(event, job) Observe(event, job)
#include "texture_decode_pool.cpp"
namespace mcla::gpu {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr bool kHasJobWait = LARECOMP_DECODE_POOL_ATOMIC_WAIT;
int checks = 0;

void Check(bool ok, const char* message) {
  ++checks;
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::_Exit(1);
  }
}

class Gate {
 public:
  void Open() {
    std::lock_guard lock(mutex_);
    open_ = true;
    cv_.notify_all();
  }

  void Wait() {
    std::unique_lock lock(mutex_);
    if (!cv_.wait_for(lock, 3s, [this] { return open_; })) {
      std::fputs("FAIL: timed out at a test gate\n", stderr);
      std::_Exit(1);
    }
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool open_ = false;
};

struct GuestBytes {
  std::atomic<bool> released{false};
  std::atomic<unsigned> reads_after_release{0};
};

class Job final : public DecodeJob {
 public:
  Job(uint64_t order, GuestBytes& guest, std::function<void()> work = {})
      : guest_(guest), work_(std::move(work)) {
    sequence = order;
  }

  bool Matches() const {
    for (size_t i = 0; i < result.size(); ++i) {
      if (result[i] != sequence * 37 + i * 89) return false;
    }
    return true;
  }

  std::atomic<unsigned> runs{0};
  std::array<uint64_t, 16> result{};
  std::thread::id owner;
  Clock::time_point finished_work;

 protected:
  void Run() override {
    runs.fetch_add(1, std::memory_order_relaxed);
    if (work_) work_();
    if (guest_.released.load(std::memory_order_acquire)) {
      guest_.reads_after_release.fetch_add(1, std::memory_order_relaxed);
    }
    owner = std::this_thread::get_id();
    for (size_t i = 0; i < result.size(); ++i) result[i] = sequence * 37 + i * 89;
    finished_work = Clock::now();
  }

 private:
  GuestBytes& guest_;
  std::function<void()> work_;
};

bool IsWait(Observation event) {
  return event == kCvWait || event == kJobWait;
}

void Configure(bool targeted, std::string_view mode) {
  larecomp::settings::mcla_gpu_texture_decode_job_wake.enabled = targeted;
  larecomp::settings::render_wait_mode.mode = mode;
  on_observation = {};
  for (auto& value : observations) value.store(0, std::memory_order_relaxed);
}

void CheckOperations(bool targeted, unsigned jobs, unsigned waited, bool spin = false) {
  const bool atomic_park = targeted && kHasJobWait && !spin;
  const unsigned locks = targeted ? (atomic_park ? 0 : waited) : jobs;
  Check(observations[kCompletionLock] == locks, "completion mutex acquisitions");
  Check(observations[kPoolBroadcast] == (targeted ? 0u : jobs), "pool broadcast count");
  Check(observations[kJobNotify] == (atomic_park ? waited : 0u), "per-address atomic notification count");
  Check(observations[kTargetedCvNotify] <= (targeted && !atomic_park ? waited : 0u), "targeted CV notification bound");
  Check(observations[kReleaseStore] == (targeted ? 0u : jobs), "legacy publication stores");
  Check(observations[kReleaseExchange] == (targeted ? jobs : 0u), "targeted publication exchanges");
}

void TakeoverAndCancel(bool targeted) {
  Configure(targeted, "auto");
  GuestBytes guest, next_guest;
  Gate worker_started, complete, worker_notifying, return_to_queue, queue_drained;
  auto blocker = std::make_shared<Job>(1, guest, [&] { worker_started.Open(); complete.Wait(); });
  auto takeover = std::make_shared<Job>(2, guest);
  auto cancelled = std::make_shared<Job>(3, guest);
  auto boundary = std::make_shared<Job>(4, guest);
  auto next = std::make_shared<Job>(5, next_guest);
  on_observation = [&](Observation event, const DecodeJob* job) {
    if (event == kWorkerDone && job == blocker.get()) {
      worker_notifying.Open();
      return_to_queue.Wait();
    }
    if (event == kWorkerDone && job == next.get()) queue_drained.Open();
  };
  DecodePool pool;
  pool.Start(1);
  pool.Submit(blocker);
  worker_started.Wait();
  pool.Submit(takeover);
  pool.Submit(cancelled);
  pool.Submit(boundary);
  Check(pool.Finish(*takeover), "render can take over a queued decode");
  Check(takeover->Matches() && takeover->owner == std::this_thread::get_id(), "render owns result");
  complete.Open();
  worker_notifying.Wait();
  pool.Quiesce(boundary->sequence);
  guest.released.store(true, std::memory_order_release);
  Check(cancelled->state() == DecodeJob::kCancelled && !pool.Finish(*cancelled), "fence cancels queued job");
  Check(boundary->state() == DecodeJob::kQueued, "fence excludes its boundary");
  // Later work uses different guest bytes. Retire the old jobs before admitting any more work.
  pool.Quiesce(boundary->sequence + 1);
  pool.Submit(next);
  return_to_queue.Open();
  queue_drained.Wait();
  pool.Stop();
  Check(blocker->Matches() && blocker->runs == 1, "finished worker published once");
  Check(takeover->runs == 1 && cancelled->runs == 0 && boundary->runs == 0, "single claim and no cancelled work");
  Check(next->done() && next->Matches(), "queue advances past the cancelled and taken-over jobs");
  Check(guest.reads_after_release == 0 && pool.TakeRanOnWorkers() == 2, "fence protects guest bytes");
  CheckOperations(targeted, 2, 0);
}

void OutOfOrderFence(bool targeted) {
  Configure(targeted, "wait");
  GuestBytes earlier_guest, later_guest;
  Gate first_started, second_started, waiting, finish_first, finish_second, second_notified;
  auto first = std::make_shared<Job>(1, earlier_guest, [&] { first_started.Open(); finish_first.Wait(); });
  auto second = std::make_shared<Job>(2, later_guest, [&] { second_started.Open(); finish_second.Wait(); });
  on_observation = [&](Observation event, const DecodeJob* job) {
    if (IsWait(event) && job == first.get()) waiting.Open();
    if (event == kWorkerDone && job == second.get()) second_notified.Open();
  };
  DecodePool pool;
  pool.Start(2);
  pool.Submit(first);
  first_started.Wait();
  pool.Submit(second);
  second_started.Wait();
  std::jthread controller([&] {
    waiting.Wait();
    finish_second.Open();
    second_notified.Wait();
    // Give a wrongly woken render thread time to return before the job it needs can finish.
    std::this_thread::sleep_for(2ms);
    finish_first.Open();
  });
  pool.Quiesce(second->sequence);
  earlier_guest.released.store(true, std::memory_order_release);
  Check(first->done(), "only the earlier job can settle the fence wait");
  Check(first->Matches() && first->runs == 1, "fence observes earlier worker writes");
  Check(pool.Finish(*second) && second->Matches() && second->runs == 1, "later result survives fence");
  Check(first->owner != second->owner, "two workers finished out of order");
  pool.Stop();
  Check(earlier_guest.reads_after_release == 0 && pool.TakeRanOnWorkers() == 2, "no post-fence guest read");
  CheckOperations(targeted, 2, 1);
}

void CompletionBeforePark(bool targeted, std::string_view mode, bool before_registration = false) {
  Configure(targeted, mode);
  GuestBytes guest;
  Gate started, finish_work, publishing;
  auto job = std::make_shared<Job>(1, guest, [&] { started.Open(); finish_work.Wait(); });
  on_observation = [&](Observation event, const DecodeJob* seen) {
    if (seen != job.get()) return;
    if (before_registration ? event == kRegister : IsWait(event)) {
      finish_work.Open();
      publishing.Wait();
    }
    if (event == kWorkerDone) publishing.Open();
  };
  DecodePool pool;
  pool.Start(1);
  pool.Submit(job);
  started.Wait();
  // A live edit after submission must leave both sides using the job's original protocol.
  larecomp::settings::mcla_gpu_texture_decode_job_wake.enabled = !targeted;
  Check(pool.Finish(*job) && job->Matches() && job->runs == 1, "completion before park is observed");
  const bool spin = mode == "spin";
  Check(observations[kSpin] == static_cast<unsigned>(spin), "explicit spin polls before the park");
  Check(observations[kRegister] == static_cast<unsigned>(targeted), "submitted protocol stayed pinned");
  const Observation wait = kHasJobWait && targeted && !spin ? kJobWait : kCvWait;
  Check(observations[wait] == (before_registration ? 0u : 1u), "park rechecks publication");
  pool.Stop();
  CheckOperations(targeted, 1, before_registration ? 0u : 1u, spin);
  Check(observations[kTargetedCvNotify] == 0, "a CV waiter that never parked needs no notification");
}

void LateCvNotification() {
  Configure(true, "spin");
  GuestBytes guest;
  Gate start_a, start_b, finish_a, finish_b, notify_a, wait_b, done_a;
  auto first = std::make_shared<Job>(1, guest, [&] { start_a.Open(); finish_a.Wait(); });
  auto second = std::make_shared<Job>(2, guest, [&] { start_b.Open(); finish_b.Wait(); });
  std::atomic<bool> wrong_notification{false};
  on_observation = [&](Observation event, const DecodeJob* job) {
    if (job == first.get()) {
      if (event == kCvWait) {
        finish_a.Open();
        notify_a.Wait();
      }
      if (event == kCompletionLock) {
        notify_a.Open();
        wait_b.Wait();
      }
      if (event == kTargetedCvNotify) wrong_notification = true;
      if (event == kWorkerDone) done_a.Open();
    }
    if (job == second.get() && event == kCvAttached) wait_b.Open();
  };
  DecodePool pool;
  pool.Start(2);
  pool.Submit(first);
  start_a.Wait();
  pool.Submit(second);
  start_b.Wait();
  std::jthread controller([&] { done_a.Wait(); finish_b.Open(); });
  Check(pool.Finish(*first) && first->Matches(), "first job settled before its CV notification");
  Check(pool.Finish(*second) && second->Matches(), "second job settled on its own transition");
  pool.Stop();
  Check(!wrong_notification, "a late completion cannot signal the next CV wait");
  CheckOperations(true, 2, 2, true);
}

void StopAndRestart(bool targeted) {
  Configure(targeted, "auto");
  GuestBytes guest;
  Gate running, stop_requested;
  auto before = std::make_shared<Job>(1, guest, [&] { running.Open(); stop_requested.Wait(); });
  auto dropped = std::make_shared<Job>(2, guest);
  auto restart = std::make_shared<Job>(3, guest);
  on_observation = [&](Observation event, const DecodeJob*) {
    if (event == kStop) stop_requested.Open();
  };
  DecodePool pool;
  pool.Start(1);
  pool.Submit(before);
  running.Wait();
  pool.Submit(dropped);
  pool.Stop();
  Check(!pool.running() && before->done() && before->Matches(), "stop joins running decode");
  Check(dropped->runs == 0, "stop drops queued work");
  pool.Start(1);
  pool.Submit(restart);
  pool.Quiesce(restart->sequence);  // Ignore the boundary even if the worker already took it.
  Check(pool.Finish(*restart) && restart->Matches(), "restart accepts and settles new work");
  pool.Stop();
  Check(restart->runs == 1 && dropped->runs == 0, "restart has no stale queued work");
}

void Measure(bool targeted, int repeat) {
  Configure(targeted, "auto");
  constexpr size_t kSamples = 192;
  std::array<double, kSamples> samples{};
  GuestBytes guest;
  Gate* release_worker = nullptr;  // Used only by the render thread's wait observation.
  Gate* unwaited_finished = nullptr;  // Published by Submit and read by the worker for even sequences.
  on_observation = [&](Observation event, const DecodeJob* job) {
    if (IsWait(event) && release_worker) release_worker->Open();
    if (event == kWorkerDone && job && job->sequence % 2 == 0 && unwaited_finished) {
      unwaited_finished->Open();
    }
  };
  DecodePool pool;
  pool.Start(1);
  for (size_t i = 0; i < samples.size(); ++i) {
    Gate started, park_attempted;
    release_worker = &park_attempted;
    auto job = std::make_shared<Job>(2 * i + 1, guest, [&] {
      started.Open();
      park_attempted.Wait();
      // Give the render thread time to reach the library wait after its observation.
      const auto until = Clock::now() + 200us;
      while (Clock::now() < until) std::this_thread::yield();
    });
    pool.Submit(job);
    started.Wait();
    Check(pool.Finish(*job), "worker completion settles wait");
    samples[i] = std::chrono::duration<double, std::micro>(Clock::now() - job->finished_work).count();
    Check(job->Matches() && job->runs == 1 && job->owner != std::this_thread::get_id(), "worker output and owner");
    release_worker = nullptr;

    Gate done_before_finish;
    unwaited_finished = &done_before_finish;
    auto early = std::make_shared<Job>(2 * i + 2, guest);
    pool.Submit(early);
    done_before_finish.Wait();
    Check(pool.Finish(*early) && early->Matches() && early->runs == 1, "already completed work remains visible");
    unwaited_finished = nullptr;
  }
  pool.Stop();
  Check(pool.TakeRanOnWorkers() == 2 * samples.size(), "every measured job ran once on the worker");
  Check(observations[kSpin] == 0, "auto went directly to the blocking protocol");
  CheckOperations(targeted, 2 * kSamples, kSamples);
  std::sort(samples.begin(), samples.end());
  std::printf("%s repeat %d jobs=%zu waited=%zu lock=%u broadcast=%u atomic-notify=%u cv-notify=%u "
              "store=%u exchange=%u register=%u end-of-work-to-Finish us p50=%.3f p99=%.3f\n",
              targeted ? (kHasJobWait ? "job-atomic" : "job-cv") : "pool", repeat, 2 * kSamples, kSamples,
              observations[kCompletionLock].load(), observations[kPoolBroadcast].load(), observations[kJobNotify].load(),
              observations[kTargetedCvNotify].load(), observations[kReleaseStore].load(),
              observations[kReleaseExchange].load(), observations[kRegister].load(),
              samples[(samples.size() - 1) / 2], samples[(samples.size() * 99 + 99) / 100 - 1]);
}

}  // namespace
}  // namespace mcla::gpu

int main() {
  using namespace mcla::gpu;
  for (bool targeted : {false, true}) {
    TakeoverAndCancel(targeted);
    OutOfOrderFence(targeted);
    CompletionBeforePark(targeted, "spin");
    CompletionBeforePark(targeted, "auto");
    StopAndRestart(targeted);
  }
  CompletionBeforePark(true, "auto", true);
  LateCvNotification();
  Measure(false, 1);
  Measure(true, 1);
  Measure(true, 2);
  Measure(false, 2);
  std::printf("texture decode pool: %d checks passed (atomic wait %s)\n", checks, kHasJobWait ? "on" : "unavailable");
}
