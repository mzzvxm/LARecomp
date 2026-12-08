#include "performance_card.h"

#include <cstdlib>
#include <iostream>

namespace perf = mcla::performance;
constexpr int64_t S = perf::kSecond;
constexpr int64_t MS = S / 1000;

#define CHECK(condition)                                                          \
  do {                                                                            \
    if (!(condition)) {                                                           \
      std::cerr << __LINE__ << ": " << #condition << " failed\n";                  \
      std::exit(1);                                                               \
    }                                                                             \
  } while (false)

int main() {
  perf::Intervals rendered;
  CHECK(rendered.Mean(2 * S).count == 0);
  rendered.Push(S);
  CHECK(rendered.Mean(S).count == 0);
  for (int i = 1; i <= 100; ++i) {
    rendered.Push(S + i * 10 * MS);
  }
  CHECK(rendered.Mean(2 * S).fps == 100);
  CHECK(rendered.Mean(2 * S).mean_ms == 10);
  rendered.Push(2 * S);
  rendered.Push(2 * S + 50 * MS);
  CHECK(rendered.Mean(2 * S + 50 * MS).count == 46);
  CHECK(rendered.Tail(2 * S + 50 * MS).count == 101);
  CHECK(rendered.Tail(2 * S + 50 * MS).p99_ms == 10);
  CHECK(rendered.Tail(2 * S + 50 * MS).low_fps == 100.0 / 3);
  CHECK(rendered.Mean(3 * S + 50 * MS).count == 0);
  CHECK(rendered.Tail(7 * S + 50 * MS).count == 0);
  rendered.Push(S);
  CHECK(rendered.Mean(S).count == 0);
  rendered.Push(3 * S);
  CHECK(rendered.Mean(3 * S).mean_ms == 2000);
  CHECK(rendered.Tail(3 * S).p99_ms == 2000);

  perf::Intervals recovery;
  recovery.Push(S);
  recovery.Push(S + 300 * MS);
  recovery.Push(S + 500 * MS);
  for (int i = 1; i <= 50; ++i) {
    recovery.Push(S + (500 + i * 10) * MS);
  }
  CHECK(recovery.Mean(2 * S).fps == 100);
  CHECK(recovery.Tail(2 * S).count == 52);

  // Two successful pacer calls for each successful real present. A missing
  // generated call makes one real-sized interval, with no estimated sample.
  perf::Intervals pacer;
  for (int i = 0; i <= 200; ++i) {
    if (i != 197) {
      pacer.Push(S + i * 5 * MS);
    }
  }
  std::vector<float> graph;
  pacer.Graph(2 * S, graph);
  CHECK(graph.size() == perf::kGraphSize);
  CHECK(graph[graph.size() - 3] == 10);
  CHECK(pacer.Mean(2 * S).fps == 198);

  pacer.Graph(2 * S + 750 * MS, graph);
  CHECK(graph.size() == perf::kGraphSize);
  pacer.Graph(3 * S, graph);
  CHECK(graph.empty());

  perf::DlssRate dlss;
  dlss.Push({S, S + 250 * MS, 22});
  dlss.Push({S + 250 * MS, S + 500 * MS, 26});
  CHECK(dlss.Read(S + 500 * MS).fps == 96);
  dlss.Push({S + 500 * MS, S + 750 * MS, 40});
  dlss.Push({S + 750 * MS, 2 * S, 10});
  dlss.Push({2 * S, 2 * S + 250 * MS, 20});
  CHECK(dlss.Read(2 * S + 250 * MS).fps == 60);
  CHECK(dlss.Read(2 * S + 250 * MS).from == S + 750 * MS);
  CHECK(dlss.Read(2 * S + 375 * MS).fps == 80);
  CHECK(dlss.Read(2 * S + 375 * MS).from == 2 * S);
  CHECK(dlss.Read(2 * S + 501 * MS).to == 0);
  dlss.Push({3 * S, 3 * S + 250 * MS, 0});
  CHECK(dlss.Read(3 * S + 250 * MS).from == 3 * S);
  CHECK(dlss.Read(3 * S + 250 * MS).fps == 0);
  CHECK(dlss.Read(5 * S).from == 0);
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t counts[] = {2, 1, 0, 2};
    dlss.Push({5 * S + i * 10 * MS, 5 * S + (i + 1) * 10 * MS, counts[i]});
  }
  CHECK(dlss.Read(5 * S + 40 * MS).fps == 125);

  const auto session = perf::Open();
  perf::BeginOverlayPass();
  perf::NoteCardDraw();
  perf::EndOverlayPass();
  CHECK(perf::ActiveSession() == session);
  perf::Publish(session, perf::Present{S, perf::Mode::kNative});
  std::vector<perf::Event> events;
  CHECK(perf::Drain(session, events) && events.size() == 1);
  perf::BeginOverlayPass();
  perf::EndOverlayPass();
  CHECK(perf::ActiveSession() == 0);
  const auto reopened = perf::Open();
  CHECK(reopened != session);
  perf::Publish(session, perf::Present{2 * S, perf::Mode::kNative});
  CHECK(perf::Drain(reopened, events) && events.empty());
  perf::Close(reopened);
  CHECK(perf::ActiveSession() == 0);
  std::cout << "performance card rules passed\n";
}
