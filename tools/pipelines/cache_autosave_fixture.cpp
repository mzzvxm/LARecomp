// Standalone guest cache lifecycle fixture. Run with test_cache_autosave.py.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "gpu/backend.h"
#include "gpu/key_guard.h"
#include "gpu/pipeline_warm_order.h"
#include "gpu/shutdown_rules.h"
#include "gpu/sync_build_log.h"
#include "gpu/xxhash_inline.h"
#include "os/file_replace.h"

namespace fixture {
using namespace std::chrono_literals;
namespace fs = std::filesystem;
namespace os = larecomp::os;
using Bytes = std::vector<uint8_t>;

struct Clock : std::chrono::steady_clock {
  static inline time_point tick{};
  static time_point now() { return tick; }
};

bool fail_move = false;
std::vector<std::chrono::seconds> snapshots;
std::vector<os::MoveResult> writes;
int errors = 0;

void Snapshot() {
  snapshots.push_back(std::chrono::duration_cast<std::chrono::seconds>(Clock::tick.time_since_epoch()));
}

os::MoveResult Publish(const fs::path& path, const void* data, size_t size, std::string* why) {
  os::MoveHooks hooks;
  if (fail_move) hooks.try_move = [](const auto&, const auto&, auto*) { return os::MoveError::kOther; };
  const auto result = os::WriteFileReplacing(path, data, size, why, {1, 0}, hooks);
  writes.push_back(result);
  return result;
}
}  // namespace fixture

namespace larecomp::settings {
struct {
  bool enabled = true;
  bool Get() const { return enabled; }
} mcla_gpu_pipeline_warm;
}  // namespace larecomp::settings

namespace mcla::gpu {
namespace {
using namespace fixture;

struct Device {
  bool HasPersistentVulkanPipelineCache() const { return false; }
  void SaveVulkanPipelineCache() {}
};
namespace hitch {
enum class Work { kPipelineIo };
enum class Event { kCacheSnapshot };
struct Scope { explicit Scope(Event) {} };
struct WorkerScope { explicit WorkerScope(Work) {} };
}  // namespace hitch

struct InputLayout;

#define REXLOG_INFO(...) ((void)0)
#define REXLOG_ERROR(...) (++fixture::errors)
#include "cache_autosave_source.inc"
#undef REXLOG_ERROR
#undef REXLOG_INFO

size_t Pipelines::LoadFile(const fs::path& path, Backend, bool) {
  if (path != cache_path_) return 0;
  stored_layouts_.push_back(std::make_unique<StoredLayout>());
  for (size_t i = 1; i <= initial_records; ++i) RecordStored(PipelineKey{.vs = i}, 0);
  return initial_records;
}

int checks = 0;
void Check(bool pass, const char* label) {
  ++checks;
  if (!pass) throw std::runtime_error(label);
}

Bytes Expected(size_t count) {
  Bytes bytes{'M', 'C', 'L', 'A', 'P', 'S', 'O', 0};
  const auto le = [&](uint64_t value, size_t width = 4) {
    for (size_t i = 0; i < width; ++i) bytes.push_back(uint8_t(value >> (i * 8)));
  };
  for (uint32_t field : {1u, 104u, 0u, 1u, uint32_t(count), 0u}) le(field);
  bytes.insert(bytes.end(), 16, 0);  // an empty layout with a zero hash
  for (size_t i = 1; i <= count; ++i) {
    le(i, 8);  // VS hash
    bytes.insert(bytes.end(), 24, 0);
    le(1);  // sample count
    bytes.insert(bytes.end(), 72, 0);  // rest of the key and the layout index
  }
  return bytes;
}

struct Run {
  Device device;
  Pipelines p;

  Run(const fs::path& root, const char* name) {
    p.cache_path_ = root / name;
    p.device_ = &device;
    p.shaders_ = &device;
    p.persist_ = true;
    p.initial_records = 1;
    Clock::tick = {};
    snapshots.clear();
    writes.clear();
    fail_move = false;
    errors = 0;
    const Bytes old = Expected(1);
    std::ofstream file(p.cache_path_, std::ios::binary);
    file.write(reinterpret_cast<const char*>(old.data()), std::streamsize(old.size()));
    file.close();
    Check(bool(file), "seed the scratch cache");
    p.LoadRecords();
  }

  ~Run() { p.JoinAutosave(); }

  void Add(uint64_t shader) { p.RecordStored(PipelineKey{.vs = shader}, 0); }

  void Tick(std::chrono::seconds at) {
    Clock::tick = Clock::time_point{} + at;
    p.Autosave();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (p.Autosaving()) {
      if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("autosave did not finish");
      std::this_thread::sleep_for(1ms);
    }
  }

  void FileIs(size_t count) const {
    std::ifstream file(p.cache_path_, std::ios::binary);
    const Bytes actual((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    Check(file.is_open() && actual == Expected(count), "cache file matches every expected byte");
  }
};

void StableRetry(const fs::path& root) {
  Run run(root, "stable.bin");
  run.Add(2);
  run.Add(2);
  fail_move = true;
  run.Tick(29s);
  Check(snapshots.empty(), "first interval has no premature snapshot");
  run.Tick(30s);
  Check(snapshots == std::vector{30s}, "one initial snapshot at 30 s");
  Check(writes == std::vector{os::MoveResult::kFailed} && errors == 1, "first write fails and is logged");
  run.FileIs(1);
  fail_move = false;
  for (auto at = 31s; at < 60s; at += 1s) run.Tick(at);
  Check(snapshots.size() == 1 && writes.size() == 1, "no retry or serialization between intervals");
  run.Tick(60s);
  run.Tick(90s);
  Check(snapshots == std::vector{30s, 60s}, "retry identical snapshot at 60 s, skip unchanged at 90 s");
  Check(writes == std::vector{os::MoveResult::kFailed, os::MoveResult::kMoved}, "one successful retry");
  run.FileIs(2);
}

void RetainedExitAfterSuccess(const fs::path& root) {
  Run run(root, "retained.bin");
  run.Add(2);
  run.Tick(30s);
  Check(run.p.StopForProcessExit() == 1, "retained exit preserves the worker handle");
  Check(snapshots == std::vector{30s} && writes == std::vector{os::MoveResult::kMoved},
        "retained exit accounts for the completed snapshot without rewriting it");
  run.FileIs(2);
}
}  // namespace
}  // namespace mcla::gpu

int main(int argc, char** argv) {
  using namespace mcla::gpu;
  if (argc != 2) return 2;
  try {
    StableRetry(argv[1]);
    RetainedExitAfterSuccess(argv[1]);
    std::printf("guest cache autosave: %d checks passed\n", checks);
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "guest cache autosave FAIL: %s\n", error.what());
    return 1;
  }
}
