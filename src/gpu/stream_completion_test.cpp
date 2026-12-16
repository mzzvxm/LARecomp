// Run with stream_completion_test.py. The probe observes the actual stream CV.

#include "stream.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <thread>

namespace {

using namespace mcla::gpu;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

unsigned checks = 0;
bool spin_wait = false;

void Require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::_Exit(1);
  }
  ++checks;
}

template <typename Predicate>
void Await(Predicate ready, const char* message) {
  const auto deadline = Clock::now() + 2s;
  while (!ready()) {
    if (Clock::now() >= deadline) Require(false, message);
    std::this_thread::yield();
  }
}

struct WaitState {
  std::mutex* mutex = nullptr;
  std::condition_variable* cv = nullptr;
  std::atomic<unsigned> predicates{0};
  std::atomic<uint64_t> sequence{0};
  std::atomic<bool> ready{false};
  std::atomic<bool> spinning{false};
  std::atomic<bool> resume_spin{true};
  std::atomic<bool> returned{false};
};

thread_local WaitState* current_wait = nullptr;
unsigned notifications = 0;  // Written by the one completion publisher.

}  // namespace

namespace completion_test {

void OnSpin() {
  if (current_wait && !current_wait->resume_spin.load(std::memory_order_relaxed)) {
    current_wait->spinning.store(true, std::memory_order_release);
    while (!current_wait->resume_spin.load(std::memory_order_relaxed)) {
      std::this_thread::yield();
    }
  }
}

bool OnPredicate(std::mutex& mutex, std::condition_variable& cv, uint64_t sequence, bool ready) {
  if (current_wait) {
    if (current_wait->predicates.load(std::memory_order_relaxed) == 0) {
      current_wait->mutex = &mutex;
      current_wait->cv = &cv;
    }
    current_wait->ready.store(ready, std::memory_order_relaxed);
    current_wait->predicates.fetch_add(1, std::memory_order_release);
    current_wait->sequence.store(sequence, std::memory_order_release);
  }
  return ready;
}

void OnNotify() { ++notifications; }

}  // namespace completion_test

// Unrelated services for the standalone build.
namespace mc {
bool FewLogicalProcessors() { return !spin_wait; }
}
namespace mcla::gpu::hitch {
void NoteGuestStreamWait(uint64_t) {}
}
namespace mcla::gpu {
int64_t QpcNow() { std::abort(); }
int64_t QpcFrequency() { std::abort(); }
bool BlockUntilQpc(int64_t, void*) { std::abort(); }
}

namespace {

uint64_t WriteWaited(CommandStream& stream, RecordType type) {
  CommandStream::Writer writer(stream);
  Require(writer.Begin(type, 0) != nullptr, "reserve waited record");
  return writer.Commit(Publication::kWaited);
}

void Wait(CommandStream& stream, uint64_t sequence, WaitState& waiter) {
  current_wait = &waiter;
  stream.WaitExecuted(sequence);
  current_wait = nullptr;
  waiter.returned.store(true, std::memory_order_release);
}

void Parked(WaitState& waiter) {
  Await([&] { return waiter.predicates.load(std::memory_order_acquire) != 0; },
        "waiter reached the completion predicate");
}

void CheckAwaiting(WaitState& waiter) {
  // Synchronize with CV enrollment before injecting a wake without completion.
  auto* mutex = waiter.mutex;
  auto* cv = waiter.cv;
  Require(mutex && cv, "completion wait is registered");
  unsigned previous;
  {
    std::lock_guard lock(*mutex);
    previous = waiter.predicates.load(std::memory_order_relaxed);
    cv->notify_all();
  }
  Await([&] {
    return waiter.predicates.load(std::memory_order_acquire) > previous ||
           waiter.returned.load(std::memory_order_acquire);
  }, "waiter rechecks its predicate");
  Require(!waiter.ready.load(std::memory_order_relaxed), "spurious wake stays below the marker");
}

void CheckPresentRoutes() {
  CommandStream stream;
  Require(stream.Initialize(1024), "initialize stream");
  stream.WaitExecuted(0);
  std::atomic<unsigned> guest_data{0};
  // Inline early release, deferred scanout with early release, normal present,
  // deferred scanout with early release disabled, and a waited readback lock.
  constexpr std::array early{true, true, false, false, false};
  constexpr std::array deferred{false, true, false, true, false};
  uint64_t held_scanout = 0;
  for (unsigned i = 0; i < early.size(); ++i) {
    const auto type = i == early.size() - 1 ? RecordType::kLock : RecordType::kPresent;
    const uint64_t sequence = WriteWaited(stream, type);
    const RecordHeader* record = stream.Next();
    Require(record && record->sequence == sequence && record->type == type &&
                (record->flags & kRecordSync) != 0,
            "consume the expected waited record");

    WaitState waiter;
    unsigned observed = 0;
    std::thread guest([&] {
      Wait(stream, sequence, waiter);
      observed = guest_data.load(std::memory_order_relaxed);
    });
    Parked(waiter);
    CheckAwaiting(waiter);
    const unsigned before = notifications;
    guest_data.store(i + 1, std::memory_order_relaxed);
    if (early[i]) {
      // Renderer::ReleaseGuest, before the present tail returns to Main.
      stream.MarkExecuted(sequence);
      Await([&] { return waiter.returned.load(std::memory_order_acquire); },
            "inline release wakes the guest before record retirement");
      Require(notifications == before + 1, "inline release issues the first notification");
    } else {
      CheckAwaiting(waiter);
      Require(notifications == before, "no completion before record retirement");
    }
    // Main always reports a waited record after Execute and Release.
    stream.Release(record);
    stream.MarkExecuted(sequence);
    guest.join();
    Require(observed == i + 1, "guest sees the data from its completion's release store");
    Require(notifications == before + 1, "one notification per waited record");

    if (held_scanout) {
      // Exercise an older marker arriving after a newer completion as a
      // defensive check. Real deferred scanout carries no completion marker.
      stream.MarkExecuted(held_scanout);
      Require(notifications == before + 1, "an older marker issues no notification");
      current_wait = &waiter;
      const unsigned predicates = waiter.predicates.load(std::memory_order_relaxed);
      stream.WaitExecuted(sequence);
      current_wait = nullptr;
      Require(waiter.predicates == predicates, "an older marker cannot regress completion");
    }
    held_scanout = deferred[i] ? sequence : 0;
  }
}

void CheckOrderAndStop() {
  CommandStream stream;
  Require(stream.Initialize(1024), "initialize stream for ordered completions");
  WaitState first;
  WaitState second;
  WaitState stopped;
  std::thread first_guest([&] { Wait(stream, 1, first); });
  std::thread second_guest([&] { Wait(stream, 2, second); });
  std::thread stop_guest([&] { Wait(stream, 3, stopped); });
  Parked(first);
  Parked(second);
  Parked(stopped);
  stream.MarkExecuted(1);
  Await([&] { return first.returned.load(std::memory_order_acquire); }, "first marker wakes first guest");
  CheckAwaiting(second);
  stream.MarkExecuted(2);
  Await([&] { return second.returned.load(std::memory_order_acquire); }, "second marker wakes second guest");
  CheckAwaiting(stopped);
  stream.Stop();
  Await([&] { return stopped.returned.load(std::memory_order_acquire); }, "Stop releases a parked guest");
  first_guest.join();
  second_guest.join();
  stop_guest.join();
  Require(stream.stopped(), "Stop publishes the shutdown state");
  stream.WaitExecuted(4);

  Require(stream.Initialize(1024), "reinitialize a stopped stream");
  WaitState restarted;
  std::thread next_guest([&] { Wait(stream, 1, restarted); });
  Parked(restarted);
  CheckAwaiting(restarted);
  stream.MarkExecuted(1);
  next_guest.join();
}

void CheckBeforeParkAndSpin() {
  CommandStream stream;
  Require(stream.Initialize(1024), "initialize stream for spin/published waits");
  std::atomic<unsigned> guest_data{0};
  guest_data.store(1, std::memory_order_relaxed);
  stream.MarkExecuted(1);
  WaitState already_complete;
  std::thread arrived_late([&] {
    Wait(stream, 1, already_complete);
  });
  arrived_late.join();
  Require(already_complete.predicates == 0, "a published marker satisfies the initial predicate");

  WaitState active;
  active.resume_spin = false;
  unsigned observed = 0;
  std::thread guest([&] {
    Wait(stream, 2, active);
    observed = guest_data.load(std::memory_order_relaxed);
  });
  Await([&] { return active.spinning.load(std::memory_order_acquire); }, "guest enters the active spin");
  guest_data.store(2, std::memory_order_relaxed);
  stream.MarkExecuted(2);
  active.resume_spin.store(true, std::memory_order_relaxed);
  guest.join();
  Require(observed == 2 && active.predicates == 0, "spin acquires the published data before parking");

  WaitState stopping;
  stopping.resume_spin = false;
  std::thread stop_guest([&] { Wait(stream, 3, stopping); });
  Await([&] { return stopping.spinning.load(std::memory_order_acquire); }, "guest spins before Stop");
  stream.Stop();
  stopping.resume_spin.store(true, std::memory_order_relaxed);
  stop_guest.join();
  Require(stopping.predicates == 0, "Stop ends the active spin before parking");
}

void Benchmark(unsigned expected) {
  constexpr unsigned kCompletions = 1024;
  std::array<double, kCompletions> samples{};
  std::array<Clock::time_point, kCompletions> started{};
  CommandStream stream;
  Require(stream.Initialize(1024), "initialize stream for replay");
  WaitState waiter;
  std::thread guest([&] {
    current_wait = &waiter;
    for (unsigned i = 0; i < kCompletions; ++i) {
      stream.WaitExecuted(i + 1);
      samples[i] = std::chrono::duration<double, std::micro>(Clock::now() - started[i]).count();
    }
  });
  Parked(waiter);
  auto* mutex = waiter.mutex;
  Require(mutex != nullptr, "benchmark completion wait is registered");
  for (unsigned i = 0; i < kCompletions; ++i) {
    Await([&] { return waiter.sequence.load(std::memory_order_acquire) == i + 1; },
          "benchmark guest reached completion wait");
    {
      std::lock_guard lock(*mutex);
    }
    started[i] = Clock::now();
    stream.MarkExecuted(i + 1);
    stream.MarkExecuted(i + 1);
  }
  guest.join();
  Require(notifications == expected * kCompletions, "expected notification count for matched completions");
  std::sort(samples.begin(), samples.end());
  const unsigned p99 = (99 * kCompletions + 99) / 100 - 1;
  std::printf("%u matched completions, %u MarkExecuted calls, %u notifications, wake p99 %.3f us\n",
              kCompletions, 2 * kCompletions, notifications, samples[p99]);
}

}  // namespace

int main(int argc, char** argv) {
  const std::string_view mode = argc == 2 ? argv[1] : "";
  if (mode == "check-cv") {
    CheckPresentRoutes();
  } else if (mode == "check-order") {
    CheckOrderAndStop();
  } else if (mode == "check-spin") {
    spin_wait = true;
    CheckBeforeParkAndSpin();
  } else if (mode == "bench-control" || mode == "bench-candidate") {
    Benchmark(mode == "bench-control" ? 2 : 1);
  } else {
    return 2;
  }
  std::printf("PASS %.*s, %u checks\n", static_cast<int>(mode.size()), mode.data(), checks);
}
