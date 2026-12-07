#include "denoiser_capture_room.h"

#include <iostream>

namespace {

namespace dc = mcla::gpu::denoiser_capture;
using dc::WriterRoom;
using namespace std::chrono_literals;

struct WriterFixture {
  size_t queued = 7;
  size_t pending = 2;
  size_t next = 2;
  dc::CaptureClock::time_point now{};
  bool stopped = false;
  int polls = 0;

  WriterRoom Check() {
    ++polls;
    if (stopped) return WriterRoom::kStopped;
    return dc::HasWriterRoom(queued, pending + next, 10) ? WriterRoom::kReady : WriterRoom::kBusy;
  }

  auto Wait(auto sleep) {
    return dc::WaitForWriterRoom([&] { return Check(); }, sleep, [&] { return now; });
  }
};

bool PendingKeepsItsReservation() {
  WriterFixture writer;
  const auto result = writer.Wait([&](auto deadline) {
    writer.now = deadline;
    if (writer.polls == 1) {
      // A completed readback transfers its reservation to the writer.
      writer.queued += writer.pending;
      writer.pending = 0;
    } else {
      --writer.queued;
    }
  });
  return result.room == WriterRoom::kReady && result.waited &&
         result.elapsed == 200ms && writer.polls == 3 &&
         !dc::HasWriterRoom(0, 11, 10) && !dc::HasWriterRoom(11, 0, 10);
}

bool StalledWriterTimesOutAndAllowsRetry() {
  WriterFixture writer;
  bool bounded = true;
  int sleeps = 0;
  const auto result = writer.Wait([&](auto deadline) {
    const auto remaining = deadline - writer.now;
    bounded &= remaining > 0ms && remaining <= 100ms;
    // Wake early, then reach the deadline while space becomes available.
    writer.now += std::min(remaining, dc::CaptureClock::duration(60ms));
    if (writer.now.time_since_epoch() == 10s) writer.queued = 0;
    ++sleeps;
  });
  const auto retry = writer.Wait([&](auto) { ++sleeps; });
  return bounded && result.room == WriterRoom::kTimedOut && result.waited &&
         result.elapsed == 10s && sleeps == 167 && writer.polls == sleeps + 2 &&
         retry.room == WriterRoom::kReady && !retry.waited && retry.elapsed == 0ms;
}

bool StopWinsOverAvailableRoom() {
  WriterFixture writer;
  const auto result = writer.Wait([&](auto deadline) {
    writer.now = deadline;
    writer.queued = 0;
    writer.stopped = true;
  });
  return result.room == WriterRoom::kStopped && result.waited &&
         result.elapsed <= 100ms && writer.polls == 2;
}

}  // namespace

int main() {
  if (!PendingKeepsItsReservation() || !StalledWriterTimesOutAndAllowsRetry() || !StopWinsOverAvailableRoom()) {
    std::cerr << "denoiser capture room failed\n";
    return 1;
  }
  std::cout << "denoiser capture room passed\n";
}
