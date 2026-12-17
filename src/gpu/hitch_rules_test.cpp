#include "hitch_rules.h"
#include "pipeline_warm_order.h"
#include "metal_compile_counts.h"
#include "metal_log_contract.h"
#include "metal_timestamp.h"
#include "metal_frame_log_rules.h"
#include "metal_pass_hitch.h"
#include "metal_hitch_sampler.h"

#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>
#include <vector>

namespace {

int checks = 0;
int failures = 0;
#define CHECK(condition) do { \
  ++checks; \
  if (!(condition)) { \
    ++failures; \
    std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
  } \
} while (false)

void TestCadence() {
  using mcla::gpu::hitch::Cadence;
  Cadence cadence;
  CHECK(!cadence.Observe(0));
  CHECK(!cadence.Observe(50));
  CHECK(cadence.Observe(50.1));
  for (int i = 0; i < 6; ++i) CHECK(!cadence.Observe(10));
  CHECK(cadence.median_ms() == 10);
  CHECK(cadence.Observe(20.1));
  CHECK(!cadence.Observe(20));
  for (int i = 0; i < 64; ++i) cadence.Observe(30);
  CHECK(cadence.median_ms() == 30);
  CHECK(!cadence.Observe(50));
  CHECK(cadence.Observe(50.1));

  Cadence transition;
  for (int i = 0; i < 64; ++i) transition.Observe(10);
  for (int i = 0; i < 31; ++i) transition.Observe(20);
  CHECK(transition.median_ms() == 10);
  CHECK(!transition.Observe(20));
  CHECK(transition.median_ms() == 20);

  Cadence even;
  for (int i = 0; i < 4; ++i) {
    even.Observe(10);
    even.Observe(20);
  }
  CHECK(even.median_ms() == 15);
}

void TestRateLimit() {
  mcla::gpu::hitch::RateLimit limit;
  for (int i = 0; i < 8; ++i) CHECK(limit.Allow(1000));
  CHECK(!limit.Allow(1999));
  CHECK(!limit.Allow(1999));
  CHECK(limit.Allow(2000));
  CHECK(limit.TakeSuppressed() == 2);
  CHECK(limit.TakeSuppressed() == 0);
}

void TestMetalCompileCounts() {
  using namespace mcla::gpu::metal_compile_counts;
  Counter counter;
  const auto before = counter.Read();
  counter.Completed(Kind::kShader);
  counter.Completed(Kind::kShader);
  counter.Completed(Kind::kGraphics);
  const auto first = counter.Read();
  CHECK(Difference(first, before) == (Counts{2, 1, 0}));
  counter.Completed(Kind::kCompute);
  CHECK(Difference(counter.Read(), first) == (Counts{0, 0, 1}));
  CHECK(counter.Read() == (Counts{2, 1, 1}));
  std::thread worker([&counter] {
    for (int i = 0; i < 1000; ++i) counter.Completed(Kind::kShader);
  });
  for (int i = 0; i < 1000; ++i) counter.Completed(Kind::kShader);
  worker.join();
  CHECK(Difference(counter.Read(), first) == (Counts{2000, 0, 1}));

  Counter frames;
  FrameRecorder recorder;
  Counts recorded{};
  unsigned console_lines = 0;
  for (int i = 0; i < 4; ++i) {
    if (i == 0) frames.Completed(Kind::kShader);
    if (i == 2) frames.Completed(Kind::kGraphics);
    if (i == 3) frames.Completed(Kind::kCompute);
    mcla::gpu::metal_log_contract::RecordFrame(true, [&] {
      recorder.Frame(frames.Read(), [&](const Counts& frame) {
        if (i == 0) return false;  // No presentation token for startup work.
        for (size_t j = 0; j < recorded.size(); ++j) recorded[j] += frame[j];
        return true;
      });
    }, [&] { ++console_lines; });
  }
  CHECK(console_lines == 0);
  mcla::gpu::metal_log_contract::RecordFrame(false, [&] { CHECK(false); }, [&] { ++console_lines; });
  CHECK(console_lines == 0);
  CHECK(recorded == frames.Read());
  CHECK(recorded == (Counts{1, 1, 1}));
  bool session_written = false;
  unsigned session_lines = 0;
  CHECK(mcla::gpu::metal_log_contract::LogSessionTotal(true, session_written, [&] { ++session_lines; }));
  CHECK(!mcla::gpu::metal_log_contract::LogSessionTotal(true, session_written, [&] { ++session_lines; }));
  CHECK(session_lines == 1);
  CHECK(!mcla::gpu::metal_log_contract::LogSessionTotal(false, session_written, [&] { ++session_lines; }));
  recorder.Frame(Counts{0, 0, 0}, [&](const Counts& delta) {
    CHECK(delta == (Counts{0, 0, 0}));
    return true;
  });
}

void TestPassDetailLogging() {
  using mcla::gpu::metal_log_contract::LogPassDetail;
  unsigned details = 0;
  CHECK(!LogPassDetail(49'999'999, [&] { ++details; }));
  CHECK(details == 0);
  CHECK(LogPassDetail(50'000'001, [&] { ++details; }));
  CHECK(details == 1);
  CHECK(!LogPassDetail(0, [&] { ++details; }));
  CHECK(details == 1);
}

void TestMetalTimestamp(bool bad_scale) {
  using mcla::gpu::metal_timestamp::Duration;
  using mcla::gpu::metal_timestamp::Sample;
  const Sample start{1000, 1000};
  const Sample end{bad_scale ? 9000u : 5000u, 3000};
  CHECK(Duration(start, end, 1250, 1750) == 1000);
  CHECK(Duration(start, end, 1000, 1000) == 0);
  CHECK(!Duration(start, end, 999, 1750));
  CHECK(!Duration(start, end, 1250, 3001));
  CHECK(!Duration(start, end, 1750, 1250));
  CHECK(!Duration(start, Sample{1000, 3000}, 1250, 1750));
  CHECK(!Duration(start, Sample{5000, 1000}, 1250, 1750));
}

void TestMetalFrameLog() {
  using mcla::gpu::metal_frame_log::DisplayHitch;
  CHECK(!DisplayHitch({}));
  CHECK(!DisplayHitch(0.0));
  CHECK(!DisplayHitch(50.0));
  CHECK(DisplayHitch(50.001));
  CHECK(!DisplayHitch(std::numeric_limits<double>::quiet_NaN()));
  CHECK(!DisplayHitch(std::numeric_limits<double>::infinity()));
  using mcla::gpu::metal_frame_log::Frame;
  using mcla::gpu::metal_frame_log::Present;
  Frame frame;
  Present generated{2.0}, real{2.1};
  frame.AddCommand();
  frame.AddCommand();
  frame.FinishCpu(12.0);
  frame.CloseCommands();
  CHECK(!frame.AddCommand());
  CHECK(!generated.Ready(frame));
  frame.CommandFinished(1.0, 1.002);
  CHECK(!generated.Ready(frame));
  frame.CommandFinished(1.001, 1.004);
  CHECK(generated.Ready(frame));
  CHECK(real.Ready(frame));
  CHECK(frame.GpuMs() && *frame.GpuMs() > 4.999 && *frame.GpuMs() < 5.001);
  CHECK(frame.CpuMs() == 12.0);
  generated.reported = true;
  CHECK(!generated.Ready(frame));
  CHECK(real.Ready(frame));

  Frame failed;
  failed.AddCommand();
  failed.CommandFinished(0, 0);
  failed.CloseCommands();
  failed.FinishCpu(3.0);
  CHECK(failed.Ready());
  CHECK(!failed.GpuMs());
  CHECK(!Present{}.Ready(failed));
  CHECK(!Present{std::numeric_limits<double>::infinity()}.Ready(failed));

  Frame empty;
  empty.CloseCommands();
  empty.FinishCpu(1.0);
  CHECK(empty.Ready());
  CHECK(!empty.GpuMs());

  Frame malformed;
  CHECK(malformed.AddCommand());
  malformed.CommandFinished(1.0, std::numeric_limits<double>::quiet_NaN());
  malformed.CloseCommands();
  malformed.FinishCpu(1.0);
  CHECK(!malformed.GpuMs());

  mcla::gpu::metal_frame_log::DisplayCadence display;
  CHECK(display.Observe(1.0) == 0);
  const auto gap = display.Observe(1.1);
  CHECK(gap && *gap > 99.99 && *gap < 100.01);
  CHECK(!display.Observe(1.05));
  const auto next = display.Observe(1.2);
  CHECK(next && *next > 99.99 && *next < 100.01);
  CHECK(!display.Observe(std::numeric_limits<double>::quiet_NaN()));
  const auto duration = mcla::gpu::metal_frame_log::DisplayDuration(1.0, 1.025);
  CHECK(duration && *duration > 24.99 && *duration < 25.01);
  CHECK(!mcla::gpu::metal_frame_log::DisplayDuration(1.0, 1.0));
  CHECK(!mcla::gpu::metal_frame_log::DisplayDuration(1.0, 0.9));

  struct DisplayRow { double displayed; int frame; };
  mcla::gpu::metal_frame_log::DisplayOrder<DisplayRow> ordered(2);
  ordered.Push({3.0, 3});
  ordered.Push({1.0, 1});
  CHECK(!ordered.Ready());
  ordered.Push({2.0, 2});
  CHECK(ordered.Ready());
  CHECK(ordered.PopOldest().frame == 1);
  CHECK(!ordered.Ready());
  CHECK(ordered.PopOldest().frame == 2);
  CHECK(ordered.PopOldest().frame == 3);
  CHECK(ordered.Empty());

  // Shutdown must write the buffered tail even when it never fills the window.
  ordered.Push({6.0, 6});
  ordered.Push({4.0, 4});
  std::vector<int> tail;
  ordered.Drain([&](DisplayRow row) { tail.push_back(row.frame); });
  CHECK((tail == std::vector<int>{4, 6}));
  CHECK(ordered.Empty());
}

void TestPipelineWarmup() {
  using namespace mcla::gpu::pipeline_warm_order;
  constexpr auto refused = [] { return false; };
  constexpr auto allowed = [] { return true; };
  CHECK(!Learn(false, 500'000'000, refused));
  CHECK(!Learn(true, 29'999'999, refused));
  CHECK(Learn(true, 30'000'000, refused));
  CHECK(!Learn(true, 30'000'000, allowed));

  struct Record {
    size_t index;
    uint64_t ns;
  };
  std::vector<Record> records;
  for (size_t i = 0; i < 200; ++i) {
    records.push_back({i, i == 0 || i > 128 ? i + 100 : 0});
  }
  const auto cost = [](const Record& r) { return r.ns; };
  const auto order = Order(records, cost);
  CHECK(order.size() == records.size());
  for (size_t i = 0; i < 128; ++i) CHECK(order[i] == &records[i]);
  for (size_t i = 0; i < 64; ++i) CHECK(order[i + 128] == &records[199 - i]);
  for (size_t i = 192; i < 200; ++i) CHECK(order[i] == &records[i - 64]);
  CHECK(Order(std::vector<Record>{}, cost).empty());

  for (Record& r : records) r.ns = 0;
  records[129].ns = records[131].ns = 100;
  const auto tied = Order(records, cost);
  CHECK(tied[128] == &records[129]);
  CHECK(tied[129] == &records[131]);
  CHECK(tied[130] == &records[128]);
  CHECK(tied[131] == &records[130]);
}

void TestMetalSlowPass() {
  using mcla::gpu::metal_hitch_sampler::WithSuspended;
  int reads = 0, resumes = 0;
  CHECK(!WithSuspended([] { return false; }, [&] { ++reads; }, [&] { ++resumes; return true; }));
  CHECK(reads == 0 && resumes == 0);
  CHECK(WithSuspended([] { return true; }, [&] { ++reads; }, [&] { ++resumes; return true; }));
  CHECK(reads == 1 && resumes == 1);
  CHECK(!WithSuspended([] { return true; }, [&] { ++reads; }, [&] { ++resumes; return false; }));
  CHECK(reads == 2 && resumes == 2);
  using mcla::gpu::metal_hitch_sampler::ShouldCapture;
  CHECK(!ShouldCapture(39999, 30000));
  CHECK(!ShouldCapture(99999, 29999));
  CHECK(ShouldCapture(100000, 0));
  CHECK(ShouldCapture(40000, 30000));
  using mcla::gpu::metal_hitch_sampler::ShouldReportFrame;
  CHECK(!ShouldReportFrame(99999));
  CHECK(ShouldReportFrame(100000));
  mcla::gpu::metal_pass_hitch::Passes passes(3);
  passes.Add(0, 4);
  passes.Add(1, 3);
  passes.Add(1, 3);
  passes.Add(2, 5);
  CHECK(passes.Largest() == 1);
  CHECK(passes.Total(1) == 6);
  CHECK(passes.Top(2) == std::vector<size_t>({1, 2}));
  CHECK(passes.Top(0).empty());
  mcla::gpu::metal_pass_hitch::Passes tied(3);
  tied.Add(2, 4);
  tied.Add(1, 4);
  CHECK(tied.Top(3) == std::vector<size_t>({1, 2}));
}

}  // namespace

int main(int argc, char** argv) {
  TestCadence();
  TestRateLimit();
  TestMetalCompileCounts();
  TestPassDetailLogging();
  TestMetalTimestamp(argc > 1 && std::strcmp(argv[1], "--bad-timestamp-scale") == 0);
  TestMetalFrameLog();
  TestMetalSlowPass();
  TestPipelineWarmup();
  std::printf("hitch_rules_test: %d checks, %d failures\n", checks, failures);
  return failures != 0;
}
