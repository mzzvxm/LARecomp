#pragma once
//
// The one lock that serialises this process' use of dbghelp, which is single-threaded: the crash report (crash_handler.cpp) holds it for the whole of a report, and the thread
// report's symbol lookups (hang_report_os.cpp) take it for the length of one lookup and give up when it is held, so a crash that happens during a look is written by itself.
// A lookup that never returns holds it for the rest of the process, so the crash report asks for it with a limit (LockWithin, kCrashReportWait) and goes on without names when
// it is not given. A crash inside a lookup happens on the thread that holds the lock: the lock knows its holder, and that crash report does not wait for itself. Made on the
// heap and never destroyed: a thread may still reach for it while the process ends.

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace larecomp {

// How long the crash report waits for dbghelp's lock before it writes the report without names: a few seconds, because a lookup that is only slow (a symbol file read from a
// network share) should still give the crash its names, and a crash that has already been waiting for them should not wait for ever.
inline constexpr std::chrono::milliseconds kCrashReportWait{3000};

// A mutex that knows which thread holds it, so that a thread can ask "is it mine?" before it tries it again (try_lock on a std::mutex the caller already holds is undefined).
class OwnedMutex {
 public:
  void lock() {
    mutex_.lock();
    owner_.store(Self(), std::memory_order_relaxed);
  }
  bool try_lock() {
    if (!mutex_.try_lock()) return false;
    owner_.store(Self(), std::memory_order_relaxed);
    return true;
  }
  void unlock() {
    owner_.store(nullptr, std::memory_order_relaxed);
    mutex_.unlock();
  }
  // True when the calling thread holds the lock. Another thread's hold, or none, is false: the owner is stored only after the lock is taken by the thread that took it, and a
  // thread reads its own mark.
  bool HeldByThisThread() const { return owner_.load(std::memory_order_relaxed) == Self(); }

 private:
  static const void* Self() {
    static thread_local char mark;
    return &mark;
  }
  std::mutex mutex_;
  std::atomic<const void*> owner_{nullptr};
};

inline OwnedMutex& DbghelpMutex() {
  static OwnedMutex* mutex = new OwnedMutex();
  return *mutex;
}

// Takes `lock` (made with std::defer_lock on the mutex), waiting at most `wait`: std::mutex has no timed wait, so this tries every few milliseconds. False: the mutex is held
// by something that is not letting go (a symbol lookup stuck in dbghelp), or by the calling thread itself (the crash is inside a lookup that holds it: waiting could not end),
// and the caller writes what it has without dbghelp.
inline bool LockWithin(std::unique_lock<OwnedMutex>& lock, std::chrono::milliseconds wait) {
  if (lock.mutex()->HeldByThisThread()) return false;
  const auto limit = std::chrono::steady_clock::now() + wait;
  for (;;) {
    if (lock.try_lock()) return true;
    if (std::chrono::steady_clock::now() >= limit) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

}  // namespace larecomp
