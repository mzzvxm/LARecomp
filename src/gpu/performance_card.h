#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <variant>
#include <vector>

namespace mcla::performance {

constexpr int64_t kSecond = 1'000'000'000;
constexpr int64_t kRateWindow = kSecond / 2;
constexpr int64_t kSlowWindow = 5 * kSecond;
constexpr size_t kGraphSize = 120;

enum class Mode { kNative, kFsr, kDlss };

struct Present {
  int64_t at;
  Mode mode;
  bool generated = false;
};

struct DlssCount {
  int64_t from;
  int64_t to;
  uint32_t count;
};

struct GpuFrame {
  int64_t at;
  uint64_t frame_ns;
  uint64_t overlay_ns;
};

struct VideoMemory {
  uint64_t used = 0;
  uint64_t budget = 0;
};

using Event = std::variant<Present, DlssCount, GpuFrame, VideoMemory>;

int64_t NowNs();

using SessionId = uint64_t;
SessionId Open();
void Close(SessionId session);
SessionId ActiveSession();
// UI thread. The SDK may remove an overlay via its toggle without calling
// OnClose. After a full native UI pass we know whether the card was drawn.
void BeginOverlayPass();
void NoteCardDraw();
void EndOverlayPass();
void Publish(SessionId session, Event event);
bool Drain(SessionId session, std::vector<Event>& events);

struct Rate {
  double fps = 0;
  double mean_ms = 0;
  int64_t from = 0;
  int64_t to = 0;
  size_t count = 0;
};

struct Slow {
  double low_fps = 0;
  double p99_ms = 0;
  size_t count = 0;
};

class Intervals {
 public:
  void Push(int64_t at);
  void Reset();
  Rate Mean(int64_t now) const;
  Slow Tail(int64_t now) const;
  void Graph(int64_t now, std::vector<float>& values) const;

 private:
  struct Sample {
    int64_t end;
    int64_t duration;
  };
  int64_t previous_ = 0;
  std::deque<Sample> samples_;
};

class DlssRate {
 public:
  void Push(DlssCount batch);
  Rate Read(int64_t now) const;

 private:
  std::deque<DlssCount> batches_;
};

}  // namespace mcla::performance
