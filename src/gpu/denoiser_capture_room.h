#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>

namespace mcla::gpu::denoiser_capture {

using CaptureClock = std::chrono::steady_clock;
inline constexpr std::chrono::milliseconds kRoomSlice{100};
inline constexpr std::chrono::seconds kRoomLimit{10};

constexpr bool HasWriterRoom(size_t queued, size_t reserved, size_t budget) {
  return reserved <= budget && queued <= budget - reserved;
}

enum class WriterRoom { kReady, kBusy, kStopped, kTimedOut };

struct RoomWait {
  WriterRoom room;
  CaptureClock::duration elapsed{};
  bool waited = false;
};

// Check also pumps completed readbacks and looks for cancellation. The sleep
// can end early when the writer frees room or stops.
template <typename Check, typename Sleep, typename Now>
RoomWait WaitForWriterRoom(Check check, Sleep sleep, Now now) {
  auto room = check();
  if (room != WriterRoom::kBusy) return {room};

  const auto start = now();
  const auto deadline = start + kRoomLimit;
  auto current = start;
  while (current < deadline) {
    sleep(std::min(current + kRoomSlice, deadline));
    room = check();
    current = now();
    if (room == WriterRoom::kStopped || (room == WriterRoom::kReady && current < deadline)) {
      return {room, current - start, true};
    }
  }
  return {WriterRoom::kTimedOut, current - start, true};
}

}  // namespace mcla::gpu::denoiser_capture
