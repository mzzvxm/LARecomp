#include "car_model_list.h"

#include <cstdio>
#include <exception>
#include <thread>

int main() {
  using mcla::native_gfx::CarModelList;
  CarModelList list;
  constexpr uint8_t racers[]{0x82, 0x04, 0x7F, 0x4C};
  constexpr uint8_t traffic[]{0x82, 0x0D, 0x8C, 0x0C};
  if (list.ForClient(traffic).owns_lock()) return 1;
  auto visit = list.ForClient(racers);
  if (!visit.owns_lock()) return 2;
  auto nested = list.ForClient(racers);
  if (!nested.owns_lock()) return 3;
  nested.unlock();

  // A render callback returned but the walk still needs the next pointer.
  // Try the destructor's mutex from another thread without a timing test.
  auto retirement = list.ForDestruction();
  if (!retirement.owns_lock()) return 4;
  auto* mutex = retirement.mutex();
  retirement.unlock();
  bool overlapped = false;
  std::thread worker([&] {
    CarModelList::Guard attempt(*mutex, std::try_to_lock);
    overlapped = attempt.owns_lock();
  });
  worker.join();
  if (overlapped) return 5;
  visit.unlock();
  std::thread cleanup([&] {
    auto guard = list.ForDestruction();
    if (!guard.owns_lock()) std::terminate();
  });
  cleanup.join();
  std::puts("Car model traversal excludes concurrent destruction.");
}
