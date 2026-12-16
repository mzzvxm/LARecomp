// MCLA GPU renderer -- texture decodes on worker threads. See texture_decode_pool.h.

#include "texture_decode_pool_start.h"

#include <algorithm>
#include <chrono>

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "render_wait_rules.h"

#ifndef LARECOMP_DECODE_POOL_TEST
#include <rex/platform/thread.h>

#include "mc_engine/core/threading.h"
#include "os/thread_name.h"
#include "os/thread_priority.h"
#include "settings/larecomp_app_settings.h"
#include "settings/generated/settings_gpu.h"
#define DECODE_POOL_OBSERVE(event, job) ((void)0)
#endif

// The supported LLVM-MinGW libc++ polls in its atomic wait. Its measured wake latency was
// milliseconds, so use the targeted CV on Windows libc++.
#if defined(__cpp_lib_atomic_wait) && __cpp_lib_atomic_wait >= 201907L && \
    !(defined(_WIN32) && defined(_LIBCPP_VERSION))
#define LARECOMP_DECODE_POOL_ATOMIC_WAIT 1
#else
#define LARECOMP_DECODE_POOL_ATOMIC_WAIT 0
#endif

namespace mcla::gpu {

namespace {

inline void CpuRelax() {
#if defined(_M_X64) || defined(__x86_64__)
  _mm_pause();
#else
  std::this_thread::yield();
#endif
}

// How long explicit spin mode polls a running job before it sleeps: a job is
// tens to a few hundred microseconds, a wake-up costs about as much.
constexpr uint32_t kSpinsBeforeSleep = 2000;

// How long a worker that has just finished a job polls for the next one before it sleeps. A burst
// of new textures hands one over every 20-40 us (the render thread's own work between two
// Submits): a worker that is polling takes it without being woken, and Submit's notify then finds
// nobody asleep, which costs the render thread nothing; a sleeping worker costs it a kernel call
// (about 3 us) per texture. Not on a PC with fewer than 8 usable logical processors, where the
// worker (the only one, or one of two) would hold a core the game's own threads can use.
constexpr std::chrono::microseconds kWorkerSpin{100};
constexpr unsigned kWorkerSpinMinProcessors = 8;

}  // namespace

void DecodeJob::HoldBytes(DecodePool& pool, uint64_t bytes) {
  ReleaseBytes();
  budget_ = pool.held_;
  bytes_ = bytes;
  budget_->fetch_add(bytes, std::memory_order_relaxed);
}

uint32_t DecodePool::AutoThreads() {
  unsigned usable = ::mc::UsableLogicalProcessors();
  if (usable == 0) {
    usable = std::thread::hardware_concurrency();
  }
  return std::min(3u, usable / 4);
}

void DecodePool::Start(uint32_t threads) {
  StartWorkers(threads, [](uint32_t, auto run) { return std::thread(run); });
}

void DecodePool::PrepareStart() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = false;
  }
  unsigned usable = ::mc::UsableLogicalProcessors();
  if (usable == 0) {
    usable = std::thread::hardware_concurrency();
  }
  spin_ = usable >= kWorkerSpinMinProcessors ? kWorkerSpin : std::chrono::microseconds{0};
}

void DecodePool::Stop() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  DECODE_POOL_OBSERVE(kStop, nullptr);
  work_cv_.notify_all();
  for (std::thread& worker : workers_) {
    if (worker.joinable()) {
      worker.join();
    }
  }
  workers_.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  queue_.clear();
  queued_.store(0, std::memory_order_relaxed);
  submitted_.clear();
}

void DecodePool::Submit(const std::shared_ptr<DecodeJob>& job) {
  if (!job || workers_.empty()) {
    return;
  }
  job->targeted_wake_ = larecomp::settings::mcla_gpu_texture_decode_job_wake.Get();
  // The finished and cancelled ones go from the list when it grows (it is cleared by Quiesce
  // at every fence too).
  if (submitted_.size() >= 512) {
    submitted_.erase(std::remove_if(submitted_.begin(), submitted_.end(),
                                    [](const std::shared_ptr<DecodeJob>& j) {
                                      return j->state() >= DecodeJob::kDone;
                                    }),
                     submitted_.end());
  }
  submitted_.push_back(job);
  bool first;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    first = queue_.empty();
    queue_.push_back(job);
    queued_.fetch_add(1, std::memory_order_release);
  }
  // Only the job that finds the queue empty wakes a worker (a wake is a kernel call, about 3 us
  // here, and a burst submits a texture every 20-40 us): the worker it wakes wakes the next one
  // while the queue still holds work (WorkerMain), and a worker that is not asleep looks at the
  // queue before it sleeps, so a job is never left behind with every worker asleep.
  if (first) {
    work_cv_.notify_one();
  }
}

void DecodePool::CompleteOnWorker(DecodeJob& job) {
  const bool targeted = job.targeted_wake_;
  uint32_t waiting = DecodeJob::kRunning;
  if (targeted) {
    DECODE_POOL_OBSERVE(kReleaseExchange, &job);
    waiting = job.state_.exchange(DecodeJob::kDone, std::memory_order_release);
  } else {
    DECODE_POOL_OBSERVE(kReleaseStore, &job);
    job.state_.store(DecodeJob::kDone, std::memory_order_release);
  }
  ran_on_workers_.fetch_add(1, std::memory_order_relaxed);

  // The worker owns a shared_ptr through notification even if the render thread saw kDone.
#if LARECOMP_DECODE_POOL_ATOMIC_WAIT
  if (waiting == DecodeJob::kWaitingOnJob) {
    DECODE_POOL_OBSERVE(kJobNotify, &job);
    job.state_.notify_one();
    return;
  }
#endif
  if (targeted) {
    if (waiting == DecodeJob::kWaitingOnPool) {
      DECODE_POOL_OBSERVE(kCompletionLock, &job);
      std::lock_guard lock(done_mutex_);
      // The waiter may already have observed kDone and moved on. Check its identity while
      // holding the lock through notify so this completion cannot wake the next job's wait.
      if (waiting_job_ == &job) {
        DECODE_POOL_OBSERVE(kTargetedCvNotify, &job);
        job_cv_.notify_one();
      }
    }
    return;
  }
  {
    // The waiter checks the state under this lock before it sleeps: taking it here, after the
    // state was stored, means a wake-up is never lost.
    DECODE_POOL_OBSERVE(kCompletionLock, &job);
    std::lock_guard<std::mutex> lock(done_mutex_);
  }
  DECODE_POOL_OBSERVE(kPoolBroadcast, &job);
  done_cv_.notify_all();
}

void DecodePool::WaitUntilSettled(DecodeJob& job) {
  const auto settled = [&job] { return job.state() >= DecodeJob::kDone; };
  if (settled()) return;
  const bool spin = render_wait::ShouldSpin(larecomp::settings::render_wait_mode.Get());
  if (spin) {
    DECODE_POOL_OBSERVE(kSpin, &job);
    for (uint32_t i = 0; i < kSpinsBeforeSleep && !settled(); ++i) {
      CpuRelax();
    }
    if (settled()) return;
  }
  const bool targeted = job.targeted_wake_;
  if (targeted) {
    // Spin retains the old 1 ms timed park after its initial polls. In blocking modes,
    // use the atomic's address when the standard library has an efficient wait.
    const uint32_t waiting = LARECOMP_DECODE_POOL_ATOMIC_WAIT && !spin
                                 ? DecodeJob::kWaitingOnJob : DecodeJob::kWaitingOnPool;
    uint32_t expected = DecodeJob::kRunning;
    DECODE_POOL_OBSERVE(kRegister, &job);
    if (!job.state_.compare_exchange_strong(expected, waiting, std::memory_order_acquire)) {
      return;  // The worker published kDone before registration, and the failed CAS acquired it.
    }
#if LARECOMP_DECODE_POOL_ATOMIC_WAIT
    if (waiting == DecodeJob::kWaitingOnJob) {
      DECODE_POOL_OBSERVE(kJobWait, &job);
      job.state_.wait(waiting, std::memory_order_acquire);
      return;
    }
#endif
  }
  DECODE_POOL_OBSERVE(kCvWait, &job);
  std::unique_lock lock(done_mutex_);
  std::condition_variable& cv = targeted ? job_cv_ : done_cv_;
  if (targeted) {
    waiting_job_ = &job;
    DECODE_POOL_OBSERVE(kCvAttached, &job);
  }
  if (spin) {
    while (!settled()) {
      cv.wait_for(lock, std::chrono::milliseconds(1), settled);
    }
  } else {
    cv.wait(lock, settled);
  }
  if (targeted) {
    waiting_job_ = nullptr;
  }
}

bool DecodePool::Finish(DecodeJob& job) {
  uint32_t expected = DecodeJob::kQueued;
  if (job.state_.compare_exchange_strong(expected, DecodeJob::kRunning,
                                         std::memory_order_acq_rel)) {
    job.Run();
    job.state_.store(DecodeJob::kDone, std::memory_order_release);
    return true;
  }
  WaitUntilSettled(job);
  return job.state() == DecodeJob::kDone;
}

void DecodePool::Quiesce(uint64_t before) {
  size_t settled = 0;
  for (; settled < submitted_.size(); ++settled) {
    DecodeJob& job = *submitted_[settled];
    if (job.sequence >= before) {
      break;
    }
    uint32_t expected = DecodeJob::kQueued;
    if (job.state_.compare_exchange_strong(expected, DecodeJob::kCancelled,
                                           std::memory_order_acq_rel)) {
      continue;
    }
    WaitUntilSettled(job);
  }
  submitted_.erase(submitted_.begin(), submitted_.begin() + std::ptrdiff_t(settled));
}

void DecodePool::WorkerMain(uint32_t index) {
  rex::platform::SetCurrentThreadName(larecomp::os::ThreadNameFor("larecomp texture decode"));
  (void)index;
  // Below the game's threads: what they leave idle is what this uses. Not the background level:
  // the render thread waits for a job a worker is running (Finish).
  larecomp::os::SetCurrentThreadIntent(larecomp::os::ThreadIntent::kBelowNormal);
  for (;;) {
    std::shared_ptr<DecodeJob> job;
    bool more;
    if (spin_.count() != 0 && queued_.load(std::memory_order_acquire) == 0) {
      // The next texture of a burst is a few tens of microseconds away: wait for it here, not
      // asleep (see kWorkerSpin).
      const auto spin_until = std::chrono::steady_clock::now() + spin_;
      for (bool found = false; !found;) {
        for (int i = 0; i < 64 && !found; ++i) {
          found = queued_.load(std::memory_order_acquire) != 0;
          if (!found) {
            CpuRelax();
          }
        }
        if (!found && std::chrono::steady_clock::now() >= spin_until) {
          break;
        }
      }
    }
    {
      std::unique_lock<std::mutex> lock(mutex_);
      work_cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
      if (stop_) {
        return;
      }
      job = std::move(queue_.front());
      queue_.pop_front();
      queued_.fetch_sub(1, std::memory_order_relaxed);
      more = !queue_.empty();
    }
    if (more) {
      work_cv_.notify_one();  // Submit woke one worker for the whole burst: this passes it on
    }
    uint32_t expected = DecodeJob::kQueued;
    if (!job->state_.compare_exchange_strong(expected, DecodeJob::kRunning,
                                             std::memory_order_acq_rel)) {
      continue;  // the render thread took it over, or it was cancelled
    }
    job->Run();
    CompleteOnWorker(*job);
    DECODE_POOL_OBSERVE(kWorkerDone, job.get());
  }
}

}  // namespace mcla::gpu
