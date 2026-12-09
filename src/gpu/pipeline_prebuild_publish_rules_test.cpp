// Standalone test. Link with src/os/file_replace.cpp.
#include "pipeline_prebuild_publish_rules.h"

#include <cstdio>
#include <fstream>
#include <iterator>

#include "pipeline_prebuild.h"

namespace fs = std::filesystem;
namespace files = larecomp::os;
namespace cache = mcla::gpu::vulkan_pipeline_cache;
using cache::PrebuildStamp;
using cache::SaveResult;
using mcla::gpu::pipeline_prebuild_publish::PublishStamp;

namespace {

constexpr char kKey[] = "mcla pipeline prebuild 1\nlist=1+0:1234\n";
constexpr char kOldKey[] = "mcla pipeline prebuild 1\nlist=1+0:9876\n";
constexpr char kReceipt[] = "# ready=1 failed=0 seconds=1.0\n";
constexpr char kCacheName[] = "vulkan_pso_00000001_00000002_00000000000000000000000000000000.cache";
constexpr char kCacheError[] = "The Vulkan pipeline cache could not be saved. See the log for details.";
constexpr char kStampError[] = "The pipeline preparation stamp could not be written: ";

struct Checks {
  int total = 0;
  int failed = 0;

  void Run(bool pass, const char* label) {
    ++total;
    if (!pass) {
      ++failed;
      std::fprintf(stderr, "FAIL: %s\n", label);
    }
  }
};

std::string Read(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

void CheckFailedSave(Checks& checks, const fs::path& stamp) {
  checks.Run(PublishStamp(SaveResult::kFailed, stamp, kKey, kCacheName, kReceipt) == kCacheError,
             "cold cache failure returns the cache reason");
  checks.Run(!fs::exists(stamp), "no artifact is created after a cold cache failure");

  const std::string old = std::string(kOldKey) + kReceipt;
  std::ofstream(stamp, std::ios::binary) << old;
  // This destination would fail too. The cache failure must win and the writer must stay idle.
  const auto blocked = stamp / "blocked.stamp";
  checks.Run(PublishStamp(SaveResult::kFailed, blocked, kKey, kCacheName, kReceipt) == kCacheError,
             "cache failure takes precedence over a stamp error");
  files::MoveHooks hooks;
  int moves = 0;
  hooks.try_move = [&](const fs::path&, const fs::path&, std::string*) {
    ++moves;
    return files::MoveError::kOther;
  };
  checks.Run(PublishStamp(SaveResult::kFailed, stamp, kKey, kCacheName, kReceipt, hooks) ==
                 kCacheError,
             "cache-save failure returns the cache reason before trying the stamp");
  checks.Run(moves == 0 && Read(stamp) == old, "cache failure preserves the existing stamp bytes");
  checks.Run(cache::CheckPrebuildStamp(Read(stamp), kOldKey, kCacheName, 33) ==
                 PrebuildStamp::kUpToDate,
             "the previous key stays valid for its payload");
  checks.Run(cache::CheckPrebuildStamp(Read(stamp), kKey, kCacheName, 33) == PrebuildStamp::kBuild,
             "the failed attempt has no stamp for the new key");
  checks.Run(PublishStamp(SaveResult::kPayload, stamp, kKey, kCacheName, kReceipt).empty() &&
                 Read(stamp) == std::string(kKey) + kReceipt,
             "a successful retry publishes the new key");
  fs::remove(stamp);
}

void CheckFailedWrite(Checks& checks, const fs::path& blocker) {
  const auto stamp = blocker / "prebuild.stamp";
  std::ofstream(blocker, std::ios::binary) << "existing file";

  const auto error = PublishStamp(SaveResult::kUnavailable, stamp, kKey, "", kReceipt);
  checks.Run(error.starts_with(kStampError) && error.find("cannot write") != std::string::npos,
             "D3D12 reports the stamp write reason when the temporary file cannot open");
  checks.Run(Read(blocker) == "existing file" && !fs::exists(stamp),
             "failed stamp write preserves the blocker and publishes no stamp");
  fs::remove(blocker);

  checks.Run(PublishStamp(SaveResult::kUnavailable, stamp, kKey, "", kReceipt).empty() &&
                 Read(stamp) == std::string(kKey) + kReceipt,
             "the same D3D12 action succeeds after repairing the parent path");
  fs::remove(stamp);
  fs::remove(blocker);
}

void CheckFailedReplace(Checks& checks, const fs::path& stamp) {
  const std::string old = std::string(kOldKey) + kReceipt;
  const std::string next = std::string(kKey) + kReceipt;
  std::ofstream(stamp, std::ios::binary) << old;

  fs::path temp;
  files::MoveHooks hooks;
  hooks.try_move = [&](const fs::path& from, const fs::path& to, std::string* why) {
    temp = from;
    checks.Run(Read(from) == next && to == stamp, "replacement sees a complete temporary stamp");
    if (why) {
      *why = "synthetic replacement refusal";
    }
    return files::MoveError::kOther;
  };
  const auto error = PublishStamp(SaveResult::kPayload, stamp, kKey, kCacheName, kReceipt, hooks);
  checks.Run(error.starts_with(kStampError) &&
                 error.find("synthetic replacement refusal") != std::string::npos,
             "the replacement failure preserves the underlying reason");
  checks.Run(error.find(stamp.filename().string()) != std::string::npos,
             "the replacement failure identifies the stamp");
  checks.Run(!temp.empty() && !fs::exists(temp), "refused replacement cleans up its temporary file");
  checks.Run(Read(stamp) == old, "refused replacement keeps the previous stamp intact");
  checks.Run(cache::CheckPrebuildStamp(Read(stamp), kKey, kCacheName, 33) == PrebuildStamp::kBuild,
             "a saved payload alone does not bless the new key");
  checks.Run(PublishStamp(SaveResult::kPayload, stamp, kKey, kCacheName, kReceipt).empty() &&
                 Read(stamp) == next,
             "repaired storage accepts a retry");
  checks.Run(PublishStamp(SaveResult::kPayload, stamp, kKey, kCacheName, kReceipt, hooks).empty() &&
                 Read(stamp) == next && !fs::exists(temp),
             "an identical stamp from another writer counts as published");
  fs::remove(stamp);
}

void CheckSuccessfulSaves(Checks& checks, const fs::path& stamp) {
  for (const auto saved : {SaveResult::kUnavailable, SaveResult::kPayload, SaveResult::kHeaderOnly}) {
    const bool unavailable = saved == SaveResult::kUnavailable;
    const bool header_only = saved == SaveResult::kHeaderOnly;
    const std::string_view name = unavailable ? "" : kCacheName;
    std::string expected = kKey;
    if (header_only) {
      expected += "# vulkan_cache=header-only " + std::string(kCacheName) + "\n";
    }
    expected += kReceipt;

    checks.Run(PublishStamp(saved, stamp, kKey, name, kReceipt).empty(),
               "D3D12, payload and header-only saves all publish a stamp");
    checks.Run(Read(stamp) == expected, "successful stamp retains its established format");
    const uint64_t loaded_bytes = unavailable ? 0 : header_only ? 32 : 33;
    checks.Run(cache::CheckPrebuildStamp(Read(stamp), kKey, name, loaded_bytes) ==
                   (header_only ? PrebuildStamp::kHeaderOnly : PrebuildStamp::kUpToDate),
               "the next action retains its established no-work result");
  }
  fs::remove(stamp);
}

}  // namespace

int main(int argc, char** argv) {
  const fs::path parent = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path();
  const auto root = files::UniqueTempPath(parent / "larecomp-prebuild-publish-test");
  if (!fs::create_directory(root)) {
    std::fputs("Could not create a fresh test directory.\n", stderr);
    return 2;
  }
  const auto stamp = root / "prebuild.stamp";
  Checks checks;
  CheckFailedSave(checks, stamp);
  CheckFailedWrite(checks, root / "blocked");
  CheckFailedReplace(checks, stamp);
  CheckSuccessfulSaves(checks, stamp);
  using mcla::gpu::PrebuildStatus;
  using mcla::gpu::PrebuildSucceeded;
  checks.Run(!PrebuildSucceeded(PrebuildStatus::kFailed), "failure requires a nonzero action exit");
  checks.Run(PrebuildSucceeded(PrebuildStatus::kBuilt) &&
                 PrebuildSucceeded(PrebuildStatus::kUpToDate) &&
                 PrebuildSucceeded(PrebuildStatus::kNotNeeded) &&
                 PrebuildSucceeded(PrebuildStatus::kNoList),
             "success and the existing no-work outcomes keep exit zero");
  std::error_code ec;
  checks.Run(fs::remove(root, ec), "no test artifacts remain");
  std::printf("Pipeline prebuild publication: %d checks, %d failed\n", checks.total, checks.failed);
  return checks.failed != 0;
}
