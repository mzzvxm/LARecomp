#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <io.h>
#else
#include <cerrno>
#include <unistd.h>
#endif

namespace larecomp::online {

// Writes a server's log lines to stdout from a thread of its own.
//
// A write to stdout can wait for as long as whoever reads it wants: selecting text
// in a Windows console window pauses it, and so does a pipe nobody empties. A server
// that writes from its network loop stops answering its players for that long. With
// this running, Write() only queues; what does not fit while the output is stuck is
// counted and dropped, never waited for.
class LogWriter {
 public:
  static constexpr size_t kMaxQueued = 1u << 20;  // bytes, some 8000 lines

  LogWriter() : state_(new State) { thread_ = std::thread(&LogWriter::Run, state_); }
  LogWriter(const LogWriter&) = delete;
  LogWriter& operator=(const LogWriter&) = delete;

  // Gives the queued lines up to a second to go out. A thread stuck in a write cannot
  // be joined, so it is left behind with its state; the process is on its way out.
  ~LogWriter() {
    const bool done = Flush(std::chrono::seconds(1));
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      state_->stop = true;
      if (!done) {
        state_->queued.clear();
        state_->lost = 0;
      }
    }
    state_->wake.notify_all();
    if (done) {
      thread_.join();
      delete state_;
    } else {
      thread_.detach();
    }
  }

  void Write(const std::string& line) {
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      if (state_->queued.size() + line.size() > kMaxQueued) {
        ++state_->lost;
        return;
      }
      state_->queued += line;
    }
    state_->wake.notify_all();
  }

  // Whether everything written so far reached stdout within the time given.
  bool Flush(std::chrono::milliseconds limit) {
    std::unique_lock<std::mutex> lock(state_->mutex);
    return state_->idle.wait_for(lock, limit, [this] {
      return state_->queued.empty() && !state_->lost && !state_->writing;
    });
  }

 private:
  struct State {
    std::mutex mutex;
    std::condition_variable wake, idle;
    std::string queued;
    uint64_t lost = 0;
    bool writing = false, stop = false;
  };

  static void Run(State* s) {
    std::unique_lock<std::mutex> lock(s->mutex);
    for (;;) {
      s->wake.wait(lock, [s] { return s->stop || !s->queued.empty() || s->lost; });
      if (s->queued.empty() && !s->lost) return;
      std::string out = std::move(s->queued);
      s->queued.clear();
      if (s->lost) {
        out += "... " + std::to_string(s->lost) + " log line(s) dropped: the output was stuck\n";
        s->lost = 0;
      }
      s->writing = true;
      lock.unlock();
      ToStdout(out);
      lock.lock();
      s->writing = false;
      s->idle.notify_all();
      if (s->stop && s->queued.empty()) return;
    }
  }

  // Straight to the descriptor: a thread left behind inside fwrite would hold the lock
  // of stdout, and the C runtime takes that lock when the process exits.
  static void ToStdout(const std::string& text) {
#ifdef _WIN32
    const int fd = _fileno(stdout);
    if (fd < 0) return;  // no output at all (a process without a console)
    size_t done = 0;
    while (done < text.size()) {
      const int n = _write(fd, text.data() + done, static_cast<unsigned>(text.size() - done));
      if (n <= 0) return;
      done += static_cast<size_t>(n);
    }
#else
    size_t done = 0;
    while (done < text.size()) {
      const ssize_t n = ::write(STDOUT_FILENO, text.data() + done, text.size() - done);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) return;
      done += static_cast<size_t>(n);
    }
#endif
  }

  State* state_;
  std::thread thread_;
};

// The writer the whole process logs through, while a LogWriterScope is alive.
struct SharedLog {
  std::mutex mutex;
  std::shared_ptr<LogWriter> writer;
  int scopes = 0;
};
inline SharedLog g_shared_log;

// Held by a server's main: WriteLog goes through a LogWriter for as long as one is alive.
class LogWriterScope {
 public:
  LogWriterScope() {
    std::lock_guard<std::mutex> lock(g_shared_log.mutex);
    if (g_shared_log.scopes++ == 0) g_shared_log.writer = std::make_shared<LogWriter>();
  }
  LogWriterScope(const LogWriterScope&) = delete;
  LogWriterScope& operator=(const LogWriterScope&) = delete;
  ~LogWriterScope() {
    std::shared_ptr<LogWriter> last;  // let go without the lock: it may wait for the output
    std::lock_guard<std::mutex> lock(g_shared_log.mutex);
    if (--g_shared_log.scopes == 0) last.swap(g_shared_log.writer);
  }
};

// One or more whole lines, each with its line feed.
inline void WriteLog(const std::string& line) {
  std::lock_guard<std::mutex> lock(g_shared_log.mutex);
  if (g_shared_log.writer) {
    g_shared_log.writer->Write(line);
    return;
  }
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fflush(stdout);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
inline void WriteLogf(const char* fmt, ...) {
  va_list args, again;
  va_start(args, fmt);
  va_copy(again, args);
  const int size = std::vsnprintf(nullptr, 0, fmt, args);
  va_end(args);
  if (size > 0) {
    std::string line(static_cast<size_t>(size) + 1, '\0');
    std::vsnprintf(line.data(), line.size(), fmt, again);
    line.pop_back();
    WriteLog(line);
  }
  va_end(again);
}

// Whether the lines logged so far are out within the time given.
inline bool FlushLog(std::chrono::milliseconds limit) {
  std::shared_ptr<LogWriter> writer;
  {
    std::lock_guard<std::mutex> lock(g_shared_log.mutex);
    writer = g_shared_log.writer;
  }
  return !writer || writer->Flush(limit);
}

}  // namespace larecomp::online
