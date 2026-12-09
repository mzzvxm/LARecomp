#include "vulkan_pipeline_cache_rules.h"

#include <cstdio>

namespace rules = mcla::gpu::vulkan_pipeline_cache;

namespace {

constexpr std::array<uint8_t, 35> kBlob{
    32, 0, 0, 0, 1, 0, 0, 0,
    0xde, 0x10, 0, 0, 0x78, 0x56, 0x34, 0x12,
    0x00, 0x04, 0x30, 0x56, 0x78, 0x9a, 0xbc, 0xde,
    0xf0, 0xc2, 0xb4, 0xa6, 0x98, 0x8a, 0x7c, 0x6e,
    0x21, 0x44, 0x05,
};
constexpr rules::Identity kIdentity{
    0x10de, 0x12345678,
    {0x00, 0x04, 0x30, 0x56, 0x78, 0x9a, 0xbc, 0xde,
     0xf0, 0xc2, 0xb4, 0xa6, 0x98, 0x8a, 0x7c, 0x6e},
};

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

void CheckBlob(Checks& checks) {
  const std::span bytes(kBlob);
  checks.Run(rules::ReadIdentity(bytes) == kIdentity, "decode both IDs and every UUID byte");
  checks.Run(rules::ValidBlob(bytes, kIdentity), "accept a matching cache blob");
  checks.Run(rules::ValidBlob(bytes.first(32), kIdentity), "accept a header-only driver cache");
  for (size_t size = 0; size < 32; ++size) {
    checks.Run(!rules::ValidBlob(bytes.first(size), kIdentity), "reject a truncated header");
  }
  for (size_t offset = 0; offset < 32; ++offset) {
    auto bad = kBlob;
    bad[offset] ^= 1;
    checks.Run(!rules::ValidBlob(bad, kIdentity), "reject a bad header or mismatched device key");
  }
  checks.Run(!rules::ValidSize(31), "reject files smaller than the header before allocating");
  checks.Run(rules::ValidSize(32), "permit the minimum cache file size");
  checks.Run(rules::ValidSize(128ull << 20), "permit a file at the size limit");
  checks.Run(!rules::ValidSize((128ull << 20) + 1), "reject an oversized cache file");
  checks.Run(!rules::ValidSize(UINT64_MAX), "reject a size that would wrap a small integer");

  const auto name = rules::FileName(kIdentity);
  checks.Run(name == "vulkan_pso_000010de_12345678_00043056789abcdef0c2b4a6988a7c6e.cache",
             "stable cache filename with fixed-width hexadecimal fields");
  auto other = kIdentity;
  ++other.vendor_id;
  checks.Run(rules::FileName(other) != name, "another vendor gets another file");
  other = kIdentity;
  ++other.device_id;
  checks.Run(rules::FileName(other) != name, "another GPU model gets another file");
  other = kIdentity;
  ++other.uuid.back();
  checks.Run(rules::FileName(other) != name, "a cache UUID change gets another file");
}

void CheckLifecycle(Checks& checks) {
  checks.Run(!rules::ShouldSave(false, 0, 0), "a cold device with no creations need not save");
  checks.Run(rules::ShouldSave(false, 1, 0), "save after a successful pipeline creation");
  checks.Run(rules::ShouldSave(false, 5, 4), "save again after more creations or a failed save");
  checks.Run(!rules::ShouldSave(false, 5, 5), "skip the exit write after an unchanged snapshot");
  checks.Run(!rules::ShouldSave(false, 4, 5), "require newer creations to save");
  checks.Run(!rules::ShouldSave(true, 5, 4), "skip snapshots on a lost device");
  checks.Run(!rules::Warm(0), "no loaded bytes means cold");
  checks.Run(!rules::Warm(32), "a header-only load has no compiled data");
  checks.Run(rules::Warm(33), "a loaded payload counts as warm");
}

void CheckStamp(Checks& checks) {
  using rules::PrebuildStamp;
  const std::string expected = "mcla pipeline prebuild 1\nbackend=Vulkan\nlist=1+0:1234\n";
  const std::string receipt = "# ready=1 failed=0 seconds=1.0\n";
  const std::string ordinary = expected + receipt;
  const auto cache_name = rules::FileName(kIdentity);
  const std::string comment = std::string(rules::kHeaderOnlyStamp) + cache_name + "\n";
  const std::string fallback = expected + comment + receipt;
  const auto decision = [&](std::string_view stamp, uint64_t loaded_bytes) {
    return rules::CheckPrebuildStamp(stamp, expected, cache_name, loaded_bytes);
  };

  checks.Run(decision(ordinary, 32) == PrebuildStamp::kBuild,
             "rebuild a matching old stamp with only a valid header");
  checks.Run(decision(ordinary, 0) == PrebuildStamp::kBuild, "rebuild a missing or rejected cache");
  checks.Run(decision(ordinary, 33) == PrebuildStamp::kUpToDate,
             "reuse an old stamp with the smallest loaded payload");
  checks.Run(decision(expected, kBlob.size()) == PrebuildStamp::kUpToDate,
             "reuse a matching stamp without comments");
  checks.Run(decision({}, 33) == PrebuildStamp::kBuild, "rebuild when the stamp is missing");
  const std::string stale = "mcla pipeline prebuild 1\nbackend=Vulkan\nlist=1+0:5678\n";
  checks.Run(decision(stale + receipt, 33) == PrebuildStamp::kBuild,
             "loaded data cannot validate a stale stamp");
  checks.Run(decision(stale + comment, 32) == PrebuildStamp::kBuild,
             "a fallback comment cannot validate a stale stamp");
  checks.Run(rules::CheckPrebuildStamp(ordinary, expected, {}, 0) == PrebuildStamp::kUpToDate,
             "reuse an ordinary stamp without Vulkan persistence");
  checks.Run(rules::CheckPrebuildStamp(stale, expected, {}, 0) == PrebuildStamp::kBuild,
             "rebuild an outdated stamp without Vulkan persistence");

  checks.Run(decision(fallback, 32) == PrebuildStamp::kHeaderOnly,
             "use the documented fallback for the matching driver and header");
  checks.Run(decision(fallback, 33) == PrebuildStamp::kUpToDate,
             "use a matching stamp when a payload is now available");
  checks.Run(decision(fallback, 0) == PrebuildStamp::kBuild,
             "the fallback requires a loaded header");
  checks.Run(decision(fallback, 31) == PrebuildStamp::kBuild,
             "the fallback cannot use a truncated header");
  auto other = kIdentity;
  other.uuid.back() ^= 1;
  checks.Run(rules::CheckPrebuildStamp(fallback, expected, rules::FileName(other), 32) ==
                 PrebuildStamp::kBuild,
             "a fallback from another cache UUID cannot skip prebuild");
  checks.Run(decision(expected + std::string(rules::kHeaderOnlyStamp) + cache_name, 32) ==
                 PrebuildStamp::kBuild,
             "a partial fallback line cannot skip prebuild");
  checks.Run(decision(expected + receipt + comment, 32) == PrebuildStamp::kBuild,
             "a later comment cannot be mistaken for a fallback receipt");
}

}  // namespace

int main() {
  Checks checks;
  CheckBlob(checks);
  CheckLifecycle(checks);
  CheckStamp(checks);
  std::printf("Vulkan pipeline cache: %d checks, %d failed\n", checks.total, checks.failed);
  return checks.failed == 0 ? 0 : 1;
}
