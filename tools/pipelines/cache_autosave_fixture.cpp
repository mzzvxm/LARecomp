// Standalone guest cache lifecycle fixture. Run with test_cache_autosave.py.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <latch>
#include <memory>
#include <mutex>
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
#include "gpu/pipeline_prebuild_publish_rules.h"
#include "gpu/pipeline_prebuild.h"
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

struct WriteGate {
  std::atomic<bool> entered{false};
  std::latch release{1};

  void Block() {
    // Only the first write waits. An unexpected second write can be detected by the test.
    if (!entered.exchange(true, std::memory_order_acq_rel)) release.wait();
  }
};

bool fail_move = false;
bool fail_temp_write = false;
WriteGate* guest_gate = nullptr;
std::vector<std::chrono::seconds> snapshots;
std::vector<os::MoveResult> writes;
int errors = 0;

void Snapshot() {
  snapshots.push_back(std::chrono::duration_cast<std::chrono::seconds>(Clock::tick.time_since_epoch()));
}

os::MoveResult Publish(const fs::path& path, const void* data, size_t size, std::string* why) {
  if (guest_gate) guest_gate->Block();
  os::MoveHooks hooks;
  if (fail_move) hooks.try_move = [](const auto&, const auto&, auto*) { return os::MoveError::kOther; };
  if (fail_temp_write) {
    hooks.after_temp_file_step = [](os::TempFileStep step, std::ofstream& file, const fs::path&) {
      if (step == os::TempFileStep::kWrite) file.setstate(std::ios::badbit);
    };
  }
  const auto result = os::WriteFileReplacing(path, data, size, why, {1, 0}, hooks);
  writes.push_back(result);
  return result;
}
}  // namespace fixture

namespace larecomp::settings {
struct {
  bool enabled = true;
  bool Get() const { return enabled; }
} mcla_gpu_pipeline_warm, mcla_gpu_pipeline_cache;
}  // namespace larecomp::settings

namespace mcla::gpu {
namespace {
using namespace fixture;

struct Device {
  bool native_cache = false;
  int native_writes = 0;
  WriteGate* native_gate = nullptr;

  bool HasPersistentVulkanPipelineCache() const { return native_cache; }
  void SaveVulkanPipelineCache() {
    ++native_writes;
    if (native_gate) native_gate->Block();
  }
};
namespace hitch {
enum class Work { kPipelineIo };
enum class Event { kCacheSnapshot };
struct Scope { explicit Scope(Event) {} };
struct WorkerScope { explicit WorkerScope(Work) {} };
}  // namespace hitch

struct InputLayout;
struct Memo { void Clear() {} };
struct ShaderStore {};

struct NativeCacheDevice {
  Bytes snapshot;
  Bytes merged;

  bool getPipelineCacheData(Bytes& data) {
    data = snapshot;
    return true;
  }

  bool loadPipelineCacheData(const uint8_t* data, size_t size) {
    merged.assign(data, data + size);
    return true;
  }
};

#define REXLOG_INFO(...) ((void)0)
#define REXLOG_ERROR(...) (++fixture::errors)
#define REXLOG_WARN(...) ((void)0)
#include "cache_autosave_source.inc"
#undef REXLOG_WARN
#undef REXLOG_ERROR
#undef REXLOG_INFO

constexpr uint64_t kLayoutHash = 0x123456789abcdef0;

size_t Pipelines::LoadFile(const fs::path& path, Backend, bool) {
  const auto before = records_.size();
  if (path == cache_path_) {
    auto layout = std::make_unique<StoredLayout>();
    layout->hash = kLayoutHash;
    auto& element = layout->elements.emplace_back();
    element.semanticName = "POSITION";
    element.semanticIndex = 2;
    element.location = 3;
    element.format = plume::RenderFormat::R32G32_FLOAT;
    element.slotIndex = 4;
    element.alignedByteOffset = 8;
    auto& slot = layout->slots.emplace_back();
    slot.index = 4;
    slot.stride = 32;
    slot.classification = plume::RenderInputSlotClassification::PER_VERTEX_DATA;
    stored_layouts_.push_back(std::move(layout));
  } else if (path.empty() || path != other_cache_path_) {
    return 0;
  }
  const size_t count = path == cache_path_ ? initial_records : other_records;
  for (size_t i = 1; i <= count; ++i) RecordStored(PipelineKey{.vs = i}, 0);
  return records_.size() - before;
}

int checks = 0;
void Check(bool pass, const char* label) {
  ++checks;
  if (!pass) throw std::runtime_error(label);
}

template <class Predicate>
void Await(Predicate done, const char* failure) {
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error(failure);
    std::this_thread::sleep_for(1ms);
  }
}

void WriteExpected(const fs::path& path, const Bytes& bytes) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
  file.close();
  Check(bool(file), "seed the scratch cache");
}

void CheckFileBytes(const fs::path& path, const Bytes& expected) {
  std::ifstream file(path, std::ios::binary);
  const Bytes actual((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  Check(file.is_open() && actual == expected, "cache file matches every expected byte in order");
}

Bytes Expected(size_t count, std::initializer_list<uint64_t> promoted = {}) {
  Bytes bytes{'M', 'C', 'L', 'A', 'P', 'S', 'O', 0};
  const auto le = [&](uint64_t value, size_t width = 4) {
    for (size_t i = 0; i < width; ++i) bytes.push_back(uint8_t(value >> (i * 8)));
  };
  for (uint32_t field : {1u, 104u, uint32_t(ActiveBackend()), 1u, uint32_t(count), 0u}) le(field);
  le(kLayoutHash, 8);
  le(1);  // element count
  le(1);  // slot count
  le(8);  // semantic name length
  bytes.insert(bytes.end(), {'P', 'O', 'S', 'I', 'T', 'I', 'O', 'N'});
  for (uint32_t field : {2u, 3u, uint32_t(plume::RenderFormat::R32G32_FLOAT), 4u, 8u,
                         4u, 32u, uint32_t(plume::RenderInputSlotClassification::PER_VERTEX_DATA)}) {
    le(field);
  }
  const auto key = [&](uint64_t shader) {
    le(shader, 8);  // VS hash
    bytes.insert(bytes.end(), 16, 0);
    le(uint32_t(kLayoutHash));
    le(0);  // topology
    le(1);  // sample count
    bytes.insert(bytes.end(), 64, 0);
    le(uint32_t(kLayoutHash >> 32));
    le(0);  // layout index
  };
  for (size_t i = 1; i <= std::min(count, size_t{128}); ++i) key(i);
  for (uint64_t shader : promoted) key(shader);
  for (size_t i = 129; i <= count; ++i) {
    if (std::find(promoted.begin(), promoted.end(), i) == promoted.end()) key(i);
  }
  return bytes;
}

struct Run {
  Device device;
  ShaderStore shaders;
  Pipelines p;
  WriteGate block;
  bool release_pending = false;

  Run(const fs::path& root, const char* name, size_t initial = 1, Backend backend = Backend::kD3D12) {
    detail::g_active_backend = backend;
    p.cache_path_ = root / name;
    p.device_ = &device;
    p.shaders_ = &shaders;
    p.persist_ = true;
    p.initial_records = initial;
    Clock::tick = {};
    snapshots.clear();
    writes.clear();
    fail_move = false;
    fail_temp_write = false;
    errors = 0;
    larecomp::settings::mcla_gpu_pipeline_warm.enabled = true;
    WriteExpected(p.cache_path_, Expected(initial));
    p.LoadRecords();
  }

  ~Run() {
    Release();
    p.JoinAutosave();
    guest_gate = nullptr;
  }

  void Add(uint64_t shader) { p.RecordStored(PipelineKey{.vs = shader}, 0); }
  void Cost(uint64_t shader, uint64_t elapsed) { p.LearnCost(PipelineKey{.vs = shader}, 0, elapsed); }
  void Wait() { Await([&] { return !p.Autosaving(); }, "autosave did not finish"); }

  void Tick(std::chrono::seconds at, bool wait = true) {
    Clock::tick = Clock::time_point{} + at;
    p.Autosave();
    if (wait) Wait();
  }

  void BeginBlockedWrite(std::chrono::seconds at, WriteGate*& gate) {
    gate = &block;
    release_pending = true;
    Tick(at, false);
    Await([&] { return block.entered.load(std::memory_order_acquire); }, "autosave did not enter the write");
  }

  void Release() {
    if (release_pending) {
      block.release.count_down();
      release_pending = false;
    }
  }

  void FinishBlockedWrite() {
    Release();
    Wait();
    guest_gate = nullptr;
    device.native_gate = nullptr;
  }

  void FileIs(size_t count, std::initializer_list<uint64_t> promoted = {}) const {
    CheckFileBytes(p.cache_path_, Expected(count, promoted));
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
  run.p.Shutdown();
  Check(snapshots.size() == 2 && writes.size() == 2, "unchanged shutdown skips serialization and write");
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

void NewRecordsDuringWrite(const fs::path& root) {
  Run run(root, "newer.bin", 129);
  run.Add(130);
  run.BeginBlockedWrite(30s, guest_gate);
  run.Add(131);
  run.Tick(60s, false);
  Check(snapshots == std::vector{30s}, "busy worker prevents overlapping snapshots");
  run.FileIs(129);
  run.FinishBlockedWrite();
  run.FileIs(130);
  run.Tick(61s);
  Check(snapshots == std::vector{30s, 61s}, "publish newest generation after worker leaves");
  Check(writes == std::vector{os::MoveResult::kMoved, os::MoveResult::kMoved}, "both snapshots published");
  run.FileIs(131);
}

void WarmOnlyDuringWrite(const fs::path& root) {
  Run run(root, "warm.bin", 132, Backend::kVulkan);
  run.Cost(130, 40'000'000);
  run.BeginBlockedWrite(30s, guest_gate);
  run.Cost(132, 80'000'000);
  run.FinishBlockedWrite();
  run.FileIs(132, {130});
  fail_move = true;
  run.Tick(60s);
  run.FileIs(132, {130});
  Check(writes.size() == 2 && writes.back() == os::MoveResult::kFailed, "new warm order stays pending after failure");
  run.Tick(89s);
  Check(snapshots == std::vector{30s, 60s}, "failed warm-only snapshot is throttled");
  fail_move = false;
  run.Tick(90s);
  run.FileIs(132, {132, 130});
  run.Cost(130, 40'000'000);
  run.Cost(130, 35'000'000);
  run.Tick(120s);
  Check(snapshots == std::vector{30s, 60s, 90s}, "completed warm order and lower cost need no save");
}

void WarmToggleAndAlreadyThere(const fs::path& root) {
  Run run(root, "toggle.bin", 130);
  run.Cost(130, 40'000'000);
  larecomp::settings::mcla_gpu_pipeline_warm.enabled = false;
  run.Tick(30s);
  Check(snapshots.empty(), "unused warm generation does not trigger a write");
  run.Add(131);
  run.Tick(31s);
  run.FileIs(131);
  larecomp::settings::mcla_gpu_pipeline_warm.enabled = true;
  WriteExpected(run.p.cache_path_, Expected(131, {130}));
  fail_move = true;
  run.Tick(61s);
  Check(writes.size() == 2 && writes.back() == os::MoveResult::kAlreadyThere && errors == 0,
        "exact bytes already in place count as a successful publication");
  run.Tick(91s);
  Check(snapshots == std::vector{31s, 61s}, "matching destination needs no additional save");
  fail_move = false;
  larecomp::settings::mcla_gpu_pipeline_warm.enabled = false;
  run.Tick(92s);
  Check(snapshots.size() == 2, "disabling warm order alone leaves the saved file in place");
  run.Add(132);
  run.Tick(93s);
  run.FileIs(132);
  larecomp::settings::mcla_gpu_pipeline_warm.enabled = true;
  run.Tick(123s);
  Check(snapshots == std::vector{31s, 61s, 93s, 123s}, "re-enable restores previously learned warm order");
  run.FileIs(132, {130});
}

void ShutdownRetry(const fs::path& root) {
  Run run(root, "shutdown.bin", 2);
  run.Add(3);
  fail_move = true;
  run.Tick(30s);
  run.FileIs(2);
  fail_move = false;
  Clock::tick = Clock::time_point{} + 31s;
  run.p.Shutdown();
  Check(snapshots == std::vector{30s, 31s}, "shutdown retries the failed snapshot immediately");
  Check(writes == std::vector{os::MoveResult::kFailed, os::MoveResult::kMoved}, "shutdown recovers failed publication");
  run.FileIs(3);
}

void ShutdownJoinsSuccess(const fs::path& root) {
  Run run(root, "joined.bin", 2);
  run.Add(3);
  run.Tick(30s);
  Clock::tick = Clock::time_point{} + 31s;
  run.p.Shutdown();
  Check(snapshots == std::vector{30s} && writes.size() == 1,
        "shutdown consumes a successful completion before deciding");
  run.FileIs(3);
}

void NativeOnly(const fs::path& root) {
  Run run(root, "native.bin", 2, Backend::kVulkan);
  run.device.native_cache = true;
  run.p.precached_.push_back(0);
  run.p.precache_finished_ = 1;
  run.Add(3);
  run.Tick(1s);
  run.Tick(29s);
  Check(run.device.native_writes == 1 && snapshots.empty() && writes.empty(),
        "native-only save neither writes nor delays a pending guest snapshot");
  run.Tick(30s);
  Check(snapshots == std::vector{30s} && writes.size() == 1, "pending guest snapshot is still due at 30 s");
  run.FileIs(3);
}

void SetupSave(const fs::path& root) {
  using Result = Pipelines::CacheSaveResult;
  Run run(root, "setup.bin", 3);
  run.p.persist_ = false;
  run.Add(4);
  fail_move = true;
  Check(run.p.SaveRecords() == Result::kFailed, "synchronous save reports refusal");
  run.FileIs(3);
  fail_move = false;
  Check(run.p.SaveRecords() == Result::kWritten, "synchronous retry publishes the pending generation");
  run.FileIs(4);
  Check(run.p.SaveRecords() == Result::kUnchanged, "synchronous save reports an unchanged generation");
  Check(snapshots == std::vector{0s, 0s} && writes == std::vector{os::MoveResult::kFailed, os::MoveResult::kMoved},
        "unchanged synchronous save skips serialization and publication");
}

void SetupPrecache(const fs::path& root) {
  using Outcome = Pipelines::SetupOutcome;
  using vulkan_pipeline_cache::PrebuildStamp;
  Run run(root, "setup-precache.bin", 3, Backend::kVulkan);
  size_t wanted_calls = 0;
  size_t worker_starts = 0;
  const auto precache = [&](size_t own_records, PrebuildStamp stamp) {
    Pipelines p;
    p.device_ = &run.device;
    p.cache_path_ = run.p.cache_path_;
    p.other_cache_path_ = root / "sibling.bin";
    p.initial_records = own_records;
    p.other_records = 4;
    auto result = p.PrecacheForSetup(run.shaders, {.wanted = [&](const Pipelines::SetupList& list) {
      ++wanted_calls;
      Check(!writes.empty() && writes.back() == os::MoveResult::kMoved,
            "setup publishes the changed guest list before consulting the stamp");
      Check(list.records == 4, "stamp check sees the merged list");
      run.FileIs(4);
      return stamp == PrebuildStamp::kBuild;
    }});
    worker_starts += p.prebuild_starts;
    return result;
  };

  fail_move = true;
  const auto refused = precache(3, PrebuildStamp::kUpToDate);
  Check(refused.outcome == Outcome::kListSaveFailed, "setup reports list refusal even with a matching stamp");
  Check(wanted_calls == 0 && worker_starts == 0, "list refusal precedes stamp check and compilation");
  Check(writes == std::vector{os::MoveResult::kFailed} && errors == 1, "setup attempts and logs only one list write");
  run.FileIs(3);
  const auto failed = DispatchSetupOutcome(refused, PrebuildStamp::kUpToDate);
  Check(!PrebuildSucceeded(failed.status) && std::string_view(ExtractedPrebuildStatusName(failed.status)) == "failed",
        "setup action maps list refusal to the failed status");

  fail_move = false;
  const auto recovered = precache(3, PrebuildStamp::kBuild);
  Check(recovered.outcome == Outcome::kBuilt && recovered.ready == 4 && worker_starts == 1,
        "setup builds after the list is available");
  const auto repeat = precache(4, PrebuildStamp::kBuild);
  Check(repeat.outcome == Outcome::kBuilt && repeat.list.hash == recovered.list.hash,
        "forced setup repeat builds the identical list");
  const auto current = precache(4, PrebuildStamp::kUpToDate);
  Check(current.outcome == Outcome::kNotWanted &&
            DispatchSetupOutcome(current, PrebuildStamp::kUpToDate).status == PrebuildStatus::kUpToDate,
        "matching stamp and complete list stay up to date");
  const auto header = precache(4, PrebuildStamp::kHeaderOnly);
  Check(header.outcome == Outcome::kNotWanted &&
            DispatchSetupOutcome(header, PrebuildStamp::kHeaderOnly).status == PrebuildStatus::kNotNeeded,
        "matching header-only stamp still reports not needed");
  Check(snapshots.size() == 2 && writes == std::vector{os::MoveResult::kFailed, os::MoveResult::kMoved} &&
            worker_starts == 2,
        "unchanged list is never serialized or rewritten on setup repeats");
}

void NativePayloadAndStamp(const fs::path& root) {
  namespace cache = vulkan_pipeline_cache;
  using cache::SaveResult;
  Bytes header(cache::kHeaderSize);
  header[0] = uint8_t(cache::kHeaderSize);
  header[4] = 1;  // header version
  Bytes payload = header;
  payload.push_back(42);
  NativeCacheDevice driver{header, {}};
  const auto folder = root / "cache";
  fs::create_directory(folder);
  const auto file = folder / cache::FileName(cache::ReadIdentity(header).value());
  WriteExpected(file, payload);
  VulkanPipelineCache known_payload;
  Check(known_payload.Initialize(driver) && driver.merged == payload, "load and merge the existing Vulkan payload");
  known_payload.NotePipelineCreated();
  Check(known_payload.Save(driver, false) == SaveResult::kFailed, "refuse a header-only replacement of a payload");
  CheckFileBytes(file, payload);

  fs::remove(file);
  driver.merged.clear();
  VulkanPipelineCache header_only;
  Check(header_only.Initialize(driver), "start a cache with no previous snapshot");
  header_only.NotePipelineCreated();
  const auto saved = header_only.Save(driver, false);
  Check(saved == SaveResult::kHeaderOnly && header_only.Save(driver, false) == SaveResult::kHeaderOnly,
        "a successful header-only save is remembered for an unchanged snapshot");
  CheckFileBytes(file, header);
  const auto stamp = root / "header-only.stamp";
  const std::string key = "mcla pipeline prebuild 1\nbackend=Vulkan\n";
  Check(pipeline_prebuild_publish::PublishStamp(saved, stamp, key, header_only.filename(), "# ready=1\n").empty(),
        "publish the header-only stamp");
  VulkanPipelineCache reopened;
  Check(reopened.Initialize(driver) && reopened.loaded_bytes() == cache::kHeaderSize && driver.merged.empty(),
        "recognize the header on reopen without merging it");
  std::ifstream file_stamp(stamp, std::ios::binary);
  const std::string actual((std::istreambuf_iterator<char>(file_stamp)), std::istreambuf_iterator<char>());
  Check(cache::CheckPrebuildStamp(actual, key, reopened.filename(), reopened.loaded_bytes()) ==
            cache::PrebuildStamp::kHeaderOnly,
        "the stamp just written is recognized on reopen");
}

void RetainedExitSavesPendingRecords(const fs::path& root) {
  for (bool write_failed : {false, true}) {
    Run run(root, write_failed ? "retained-retry.bin" : "retained-new.bin");
    run.Add(2);
    fail_temp_write = write_failed;
    run.Tick(30s);
    run.FileIs(write_failed ? 1 : 2);
    if (!write_failed) run.Add(3);
    fail_temp_write = false;
    Check(run.p.StopForProcessExit() == 1 && writes.size() == 2 && writes.back() == os::MoveResult::kMoved,
          "idle retained exit publishes new or previously refused records without joining");
    run.FileIs(write_failed ? 2 : 3);
  }
}

void RetainedExitDuringGuestWrite(const fs::path& root) {
  Run run(root, "retained-guest.bin");
  run.Add(2);
  run.BeginBlockedWrite(30s, guest_gate);
  run.Add(3);
  Check(run.p.StopForProcessExit() == 1, "retained exit leaves the guest worker handle alive");
  Check(snapshots == std::vector{30s}, "retained exit does not compete with an in-flight guest write");
  run.FileIs(1);
  run.FinishBlockedWrite();
  run.FileIs(2);
}

void RetainedExitDuringNativeWrite(const fs::path& root) {
  Run run(root, "retained-native.bin", 2, Backend::kVulkan);
  run.device.native_cache = true;
  run.p.precached_.push_back(0);
  run.p.precache_finished_ = 1;
  run.Add(3);
  run.BeginBlockedWrite(1s, run.device.native_gate);
  Check(run.p.StopForProcessExit() == 1, "retained exit leaves the native worker handle alive");
  Check(snapshots == std::vector{1s} && writes == std::vector{os::MoveResult::kMoved},
        "native-only work still allows a synchronous guest save at retained exit");
  run.FileIs(3);
  run.FinishBlockedWrite();
}
}  // namespace
}  // namespace mcla::gpu

int main(int argc, char** argv) {
  using namespace mcla::gpu;
  if (argc != 2) return 2;
  int failures = 0;
  for (auto run : {StableRetry, NewRecordsDuringWrite, WarmOnlyDuringWrite, WarmToggleAndAlreadyThere,
                  ShutdownRetry, ShutdownJoinsSuccess, NativeOnly, SetupSave, SetupPrecache,
                  NativePayloadAndStamp, RetainedExitAfterSuccess, RetainedExitSavesPendingRecords,
                  RetainedExitDuringGuestWrite, RetainedExitDuringNativeWrite}) {
    try {
      run(argv[1]);
    } catch (const std::exception& error) {
      std::fprintf(stderr, "pipeline cache fixture FAIL: %s\n", error.what());
      ++failures;
    }
  }
  std::printf("Pipeline cache fixture: %d checks, %d cases failed\n", checks, failures);
  return failures != 0;
}
